//! snowdrive - Snow's emulator core (snow_core), headless, driven by text
//! commands on a FIFO. Quill's 68000 + MacTCP test rig.
//!
//! Why: Snow emulates a Mac Plus/SE at the hardware level (a real 68000)
//! AND a DaynaPORT SCSI/Link Ethernet adapter with userland NAT - the only
//! emulator here that has both. Its own app is a GUI, and driving a GUI
//! means taking over the desktop of a Mac someone is using. This runs the
//! same core with no window: input goes in as commands, the screen comes
//! out as PNGs, like the BasiliskII debug FIFO (emulation/README.md).
//!
//! usage: snowdrive --rom MacPlus.ROM [--model plus|se|classic|se30|iicx|iix]
//!                  [--vrom VIDEO.ROM] [--ram-mb 4]
//!                  [--scsi ID:image.hda]... [--eth ID] [--shared DIR]
//!                  [--speed accurate|video|uncapped]
//!                  [--se30-live]  Linux ADB mouse and changed 512x342
//!                                 gray frames on stdout (scripts/snow/live.py)
//!                  [--pram FILE]               (apple-linux: persistent 256-byte PRAM;
//!                                               byte 0x8A |= 0x05 = 32-bit addressing)
//!                  [--serial a|b:TCPPORT]...   (apple-linux: SCC channel A=modem,
//!                                               B=printer, bridged to a TCP listener)
//!                  [--hold]                    (apple-linux: run only while a command is
//!                                               queued; with nothing to do the model stops,
//!                                               so emulated time passes only in `wait` and a
//!                                               script's host delays never reach the guest)
//!                  [--serial-log a|b:FILE]...  (apple-linux: append what the guest sends
//!                                               on that channel to FILE, no TCP; use with
//!                                               the `serial` command for input)
//!                  --fifo /tmp/snow-<task>.fifo --ack /tmp/snow-<task>.ack
//!
//! The 68030 machines need a second ROM, --vrom: the SE/30's own video ROM
//! (se30), or a Macintosh Display Card 8-24 ROM, 341-0868 (iicx/iix; add
//! --toby for the older Toby card's 342-0008 instead).
//!
//! FIFO commands, one per line (coordinates are guest screen pixels):
//!   move X Y | down | up | click X Y
//!   rel DX DY                             signed ADB motion (--se30-live)
//!   key CODE [cmd] [shift] [opt] [ctrl]   CODE = Mac ADB key code (decimal or 0x..)
//!   type TEXT                             US layout, ASCII only
//!   wait MS                               EMULATED milliseconds - deterministic
//!   shot PATH.png | state PATH | speed accurate|video|uncapped | reset | quit
//!   trap PATH                             on the next address error, write the
//!                                         CPU registers and the last instructions
//!                                         and A-traps to PATH, then carry on (the
//!                                         bomb still appears). Ack: "trapped: ..."
//!   dump PATH                             registers, histories and stack of a
//!                                         guest that has HUNG, wherever it is
//!   clock                                 write "clock: <emulated CPU cycles since
//!                                         power-on>" to the ack file - to time
//!                                         something in emulated time from a script
//!                                         that polls with screenshots
//!   profile start CYCLES [STACK-BYTES]    sample the PC (and a walk up the stack
//!                                         for return addresses, Toolbox/OS trap
//!                                         frames and the A6 chain, STACK-BYTES
//!                                         deep, default 4096) every CYCLES emulated CPU
//!                                         cycles, jittered +-50%; host speed does
//!                                         not change it. Needs a build with the
//!                                         `profiler` feature (build-profiler.sh).
//!   stats PATH                            (profiler build) write the CPU's event counters
//!                                         since power-on: exceptions by vector (interrupts
//!                                         by their autovector), CRP loads and PFLUSHes,
//!                                         with the cycle count (tools/speed/snow-bench.py)
//!   count start FILE                      (profiler build) count, from now on, every
//!                                         arrival of the CPU in supervisor mode at the
//!                                         addresses FILE lists, one per line:
//!                                         `ADDR [FIELD[,FIELD[,FIELD]]]` (hex address;
//!                                         fields d0..d7 a0..a6 task arg1..arg4 make the key
//!                                         a hit is counted under: a register, the current
//!                                         Linux task, or a stack argument at entry)
//!   count stop PATH                       write `H ADDR COUNT KEY KEY KEY FIRST LAST` lines
//!                                         to PATH (hex, then the decimal CPU cycles of the
//!                                         key's first and last arrival: pccount v2)
//!   serial a|b TEXT                       (profiler build) queue TEXT and a newline on
//!                                         that SCC channel's receiver now, in emulated
//!                                         time: a command for a guest shell whose
//!                                         arrival does not depend on the host
//!   profile stop PATH                     write the samples to PATH and guest RAM
//!                                         to PATH.ram (for finding the app's
//!                                         load address); emulation/profile-report.py
//!                                         turns them into per-function and
//!                                         per-trap time
//! Each finished command appends "ok: <command>" (or "error: ...") to the ack
//! file, so a script can wait for it.

use std::collections::VecDeque;
use std::fs::{self, File, OpenOptions};
use std::io::{BufRead, BufReader, BufWriter, Write};
use std::path::PathBuf;
use std::sync::mpsc;
use std::thread;

use anyhow::{Context, Result, bail};
use snow_core::emulator::Emulator;
use snow_core::emulator::MouseMode;
use snow_core::cpu_m68k::cpu::HistoryEntry;
use snow_core::emulator::comm::{Breakpoint, EmulatorCommand, EmulatorEvent, EmulatorSpeed};
use snow_core::keymap::{KeyEvent, Keymap};
use snow_core::mac::{ExtraROMs, MacModel};
use snow_core::mac::scsi::ethernet::EthernetLinkType;
use snow_core::mac::scc::SccCh;
use snow_core::mac::serial_bridge::SerialBridgeConfig;
use snow_core::tickable::Tickable;

/// Mac Plus/SE CPU clock: 7.8336 MHz. Waits are counted in emulated cycles
/// (apple-linux copy: `wait` uses cpu_hz(model), so 1 ms is 1 ms on the 030s too).
const CYCLES_PER_MS: u64 = 7834;

const ADB_CMD: u8 = 0x37;
const ADB_SHIFT: u8 = 0x38;
const ADB_OPT: u8 = 0x3A;
const ADB_CTRL: u8 = 0x3B;

/// One step the main loop executes. Compound commands (click, key, type)
/// expand into these, so every wait between them is in emulated time.
enum Step {
    Mouse(u16, u16),
    Relative(i16, i16),
    Button(bool),
    KeyDown(u8),
    KeyUp(u8),
    Wait(u64),
    Shot(PathBuf),
    State(PathBuf),
    Speed(EmulatorSpeed),
    Reset,
    Quit,
    Trap(PathBuf),
    /// Stop the CPU for a moment and write registers + recent history to
    /// PATH, wherever it happens to be - for a guest that has HUNG rather
    /// than crashed (no address error for `trap` to catch).
    Dump(PathBuf),
    /// `profile start`: sample every N emulated cycles, M bytes of stack.
    ProfileStart(u64, u32),
    /// `profile stop PATH`
    ProfileStop(PathBuf),
    /// `clock`: the emulated cycle count, written to the ack file.
    Clock,
    /// `count start FILE`: exact PC-arrival counts (profiler build).
    CountStart(PathBuf),
    /// `count stop PATH`
    CountStop(PathBuf),
    /// `stats PATH`: CPU event counters (profiler build).
    Stats(PathBuf),
    /// `serial a|b TEXT`: bytes for the guest's SCC receiver (profiler build).
    Serial(SccCh, Vec<u8>),
    /// Written to the ack file when reached - the end of one FIFO command.
    Ack(String),
}

struct Args {
    rom: PathBuf,
    model: MacModel,
    vrom: Option<PathBuf>,
    toby: bool,
    ram_mb: usize,
    scsi: Vec<(usize, PathBuf)>,
    eth: Option<usize>,
    serial: Vec<(SccCh, u16)>,
    serial_log: Vec<(SccCh, PathBuf)>,
    pram: Option<PathBuf>,
    shared: Option<PathBuf>,
    speed: EmulatorSpeed,
    live: bool,
    hold: bool,
    fifo: PathBuf,
    ack: PathBuf,
}

fn parse_args() -> Result<Args> {
    let mut a = std::env::args().skip(1);
    let mut rom = None;
    let mut model = MacModel::Plus;
    let mut vrom = None;
    let mut toby = false;
    let mut ram_mb = 4;
    let mut scsi = vec![];
    let mut eth = None;
    let mut serial = vec![];
    let mut serial_log = vec![];
    let mut pram = None;
    let mut shared = None;
    let mut speed = EmulatorSpeed::Accurate;
    let mut live = false;
    let mut hold = false;
    let mut fifo = None;
    let mut ack = None;
    while let Some(flag) = a.next() {
        let mut val = || a.next().with_context(|| format!("{flag} needs a value"));
        match flag.as_str() {
            "--rom" => rom = Some(PathBuf::from(val()?)),
            "--model" => {
                model = match val()?.as_str() {
                    "plus" => MacModel::Plus,
                    "se" => MacModel::SE,
                    "classic" => MacModel::Classic,
                    "se30" => MacModel::SE30,
                    "iicx" => MacModel::MacIIcx,
                    "iix" => MacModel::MacIIx,
                    m => bail!("unknown model {m}"),
                }
            }
            "--vrom" => vrom = Some(PathBuf::from(val()?)),
            "--toby" => toby = true,
            "--ram-mb" => ram_mb = val()?.parse()?,
            "--scsi" => {
                let v = val()?;
                let (id, path) = v.split_once(':').context("--scsi ID:PATH")?;
                scsi.push((id.parse()?, PathBuf::from(path)));
            }
            "--eth" => eth = Some(val()?.parse()?),
            "--pram" => pram = Some(PathBuf::from(val()?)),
            "--serial" => {
                let v = val()?;
                let (ch, port) = v.split_once(':').context("--serial a|b:PORT")?;
                let ch = match ch {
                    "a" | "A" => SccCh::A,
                    "b" | "B" => SccCh::B,
                    c => bail!("unknown SCC channel {c}"),
                };
                serial.push((ch, port.parse()?));
            }
            "--serial-log" => {
                let v = val()?;
                let (ch, path) = v.split_once(':').context("--serial-log a|b:FILE")?;
                let ch = match ch {
                    "a" | "A" => SccCh::A,
                    "b" | "B" => SccCh::B,
                    c => bail!("unknown SCC channel {c}"),
                };
                serial_log.push((ch, PathBuf::from(path)));
            }
            "--shared" => shared = Some(PathBuf::from(val()?)),
            "--se30-live" => live = true,
            "--hold" => hold = true,
            "--speed" => speed = parse_speed(&val()?)?,
            "--fifo" => fifo = Some(PathBuf::from(val()?)),
            "--ack" => ack = Some(PathBuf::from(val()?)),
            f => bail!("unknown flag {f}"),
        }
    }
    if live && !matches!(model, MacModel::SE30) {
        bail!("--se30-live requires --model se30");
    }
    Ok(Args {
        rom: rom.context("--rom is required")?,
        model,
        vrom,
        toby,
        ram_mb,
        scsi,
        eth,
        serial,
        serial_log,
        pram,
        shared,
        speed,
        live,
        hold,
        fifo: fifo.context("--fifo is required")?,
        ack: ack.context("--ack is required")?,
    })
}

fn parse_speed(s: &str) -> Result<EmulatorSpeed> {
    Ok(match s {
        "accurate" => EmulatorSpeed::Accurate,
        "video" => EmulatorSpeed::Video,
        "uncapped" => EmulatorSpeed::Uncapped,
        "dynamic" => EmulatorSpeed::Dynamic,
        s => bail!("unknown speed {s}"),
    })
}

fn parse_code(s: &str) -> Result<u8> {
    Ok(if let Some(hex) = s.strip_prefix("0x") { u8::from_str_radix(hex, 16)? } else { s.parse()? })
}

/// US-layout ASCII to (ADB code, shift).
fn ascii_key(c: char) -> Option<(u8, bool)> {
    const LOWER: &[(char, u8)] = &[
        ('a', 0), ('s', 1), ('d', 2), ('f', 3), ('h', 4), ('g', 5), ('z', 6), ('x', 7), ('c', 8), ('v', 9),
        ('b', 11), ('q', 12), ('w', 13), ('e', 14), ('r', 15), ('y', 16), ('t', 17), ('1', 18), ('2', 19),
        ('3', 20), ('4', 21), ('6', 22), ('5', 23), ('=', 24), ('9', 25), ('7', 26), ('-', 27), ('8', 28),
        ('0', 29), (']', 30), ('o', 31), ('u', 32), ('[', 33), ('i', 34), ('p', 35), ('l', 37), ('j', 38),
        ('\'', 39), ('k', 40), (';', 41), ('\\', 42), (',', 43), ('/', 44), ('n', 45), ('m', 46), ('.', 47),
        ('`', 50), (' ', 49),
    ];
    const SHIFTED: &[(char, char)] = &[
        ('!', '1'), ('@', '2'), ('#', '3'), ('$', '4'), ('%', '5'), ('^', '6'), ('&', '7'), ('*', '8'),
        ('(', '9'), (')', '0'), ('_', '-'), ('+', '='), ('{', '['), ('}', ']'), ('|', '\\'), (':', ';'),
        ('"', '\''), ('<', ','), ('>', '.'), ('?', '/'), ('~', '`'),
    ];
    let find = |ch: char| LOWER.iter().find(|(k, _)| *k == ch).map(|(_, v)| *v);
    if c.is_ascii_uppercase() {
        return find(c.to_ascii_lowercase()).map(|k| (k, true));
    }
    if let Some((_, base)) = SHIFTED.iter().find(|(s, _)| *s == c) {
        return find(*base).map(|k| (k, true));
    }
    find(c).map(|k| (k, false))
}

fn key_steps(steps: &mut VecDeque<Step>, code: u8, mods: &[u8]) {
    for m in mods {
        steps.push_back(Step::KeyDown(*m));
        steps.push_back(Step::Wait(20));
    }
    steps.push_back(Step::KeyDown(code));
    steps.push_back(Step::Wait(60));
    steps.push_back(Step::KeyUp(code));
    for m in mods.iter().rev() {
        steps.push_back(Step::Wait(20));
        steps.push_back(Step::KeyUp(*m));
    }
    steps.push_back(Step::Wait(40));
}

/// One FIFO line into steps. Errors are reported in the ack file.
fn expand(line: &str, steps: &mut VecDeque<Step>) -> Result<()> {
    // Only the line ending comes off the end: `type` keeps a trailing space.
    let line = line.trim_start().trim_end_matches(['\r', '\n']);
    if line.trim().is_empty() || line.starts_with('#') {
        return Ok(());
    }
    let (cmd, rest) = line.split_once(' ').unwrap_or((line, ""));
    let nums = || -> Result<Vec<u16>> { rest.split_whitespace().map(|n| Ok(n.parse::<u16>()?)).collect() };
    match cmd {
        "rel" => {
            let mut fields = rest.split_whitespace();
            let x = fields.next().context("rel DX DY")?.parse()?;
            let y = fields.next().context("rel DX DY")?.parse()?;
            steps.push_back(Step::Relative(x, y));
        }
        "move" => {
            let n = nums()?;
            steps.push_back(Step::Mouse(n[0], n[1]));
        }
        "down" => steps.push_back(Step::Button(true)),
        "up" => steps.push_back(Step::Button(false)),
        "click" => {
            let n = nums()?;
            steps.push_back(Step::Mouse(n[0], n[1]));
            steps.push_back(Step::Wait(80));
            steps.push_back(Step::Button(true));
            steps.push_back(Step::Wait(150));
            steps.push_back(Step::Button(false));
            steps.push_back(Step::Wait(80));
        }
        "key" => {
            let mut parts = rest.split_whitespace();
            let code = parse_code(parts.next().context("key CODE")?)?;
            let mods: Vec<u8> = parts
                .map(|m| match m {
                    "cmd" => Ok(ADB_CMD),
                    "shift" => Ok(ADB_SHIFT),
                    "opt" => Ok(ADB_OPT),
                    "ctrl" => Ok(ADB_CTRL),
                    m => bail!("unknown modifier {m}"),
                })
                .collect::<Result<_>>()?;
            key_steps(steps, code, &mods);
        }
        "type" => {
            for c in rest.chars() {
                let (code, shift) = ascii_key(c).with_context(|| format!("cannot type {c:?}"))?;
                key_steps(steps, code, if shift { &[ADB_SHIFT] } else { &[] });
            }
        }
        "wait" => steps.push_back(Step::Wait(rest.trim().parse()?)),
        "shot" => steps.push_back(Step::Shot(PathBuf::from(rest.trim()))),
        "state" => steps.push_back(Step::State(PathBuf::from(rest.trim()))),
        "speed" => steps.push_back(Step::Speed(parse_speed(rest.trim())?)),
        "trap" => steps.push_back(Step::Trap(PathBuf::from(rest.trim()))),
        "dump" => steps.push_back(Step::Dump(PathBuf::from(rest.trim()))),
        "profile" => {
            let mut parts = rest.split_whitespace();
            match parts.next() {
                Some("start") => {
                    let every: u64 = parts.next().context("profile start CYCLES [STACK-BYTES]")?.parse()?;
                    let stack: u32 = parts.next().map(str::parse).transpose()?.unwrap_or(4096);
                    if !cfg!(feature = "profiler") {
                        bail!("this snowdrive was built without the profiler (emulation/snowdrive/build-profiler.sh)");
                    }
                    steps.push_back(Step::ProfileStart(every, stack));
                }
                Some("stop") => {
                    steps.push_back(Step::ProfileStop(PathBuf::from(parts.next().context("profile stop PATH")?)))
                }
                _ => bail!("profile start CYCLES [STACK-BYTES] | profile stop PATH"),
            }
        }
        "clock" => steps.push_back(Step::Clock),
        "count" => {
            if !cfg!(feature = "profiler") {
                bail!("count needs a build with the profiler (build-linux.sh with PROFILER=1)");
            }
            let mut parts = rest.split_whitespace();
            match (parts.next(), parts.next()) {
                (Some("start"), Some(f)) => steps.push_back(Step::CountStart(PathBuf::from(f))),
                (Some("stop"), Some(f)) => steps.push_back(Step::CountStop(PathBuf::from(f))),
                _ => bail!("count start FILE | count stop PATH"),
            }
        }
        "stats" => {
            if !cfg!(feature = "profiler") {
                bail!("stats needs a build with the profiler (build-linux.sh with PROFILER=1)");
            }
            steps.push_back(Step::Stats(PathBuf::from(rest.trim())));
        }
        "serial" => {
            if !cfg!(feature = "profiler") {
                bail!("serial needs a build with the profiler (build-linux.sh with PROFILER=1)");
            }
            let (ch, text) = rest.split_once(' ').unwrap_or((rest, ""));
            let ch = match ch {
                "a" | "A" => SccCh::A,
                "b" | "B" => SccCh::B,
                c => bail!("serial a|b TEXT: unknown channel {c}"),
            };
            let mut bytes = text.as_bytes().to_vec();
            bytes.push(b'\n');
            steps.push_back(Step::Serial(ch, bytes));
        }
        "reset" => steps.push_back(Step::Reset),
        "quit" => steps.push_back(Step::Quit),
        c => bail!("unknown command {c}"),
    }
    steps.push_back(Step::Ack(line.to_string()));
    Ok(())
}

fn write_png(path: &PathBuf, width: u16, height: u16, rgba: &[u8]) -> Result<()> {
    let mut enc = png::Encoder::new(BufWriter::new(File::create(path)?), width.into(), height.into());
    enc.set_color(png::ColorType::Rgba);
    enc.set_depth(png::BitDepth::Eight);
    enc.write_header()?.write_image_data(rgba)?;
    Ok(())
}

/// Registers, then the last 10,000 instructions (all the core keeps) (PC, raw bytes, effective
/// address) and the last 2,000 A-traps, oldest first. PCs are what you match
/// against the build's code resource (docs/OPEN_ITEMS.md, Rick's report).
fn write_trap_dump(path: &PathBuf, regs: &str, history: &[HistoryEntry], traps: &[(u32, u16)]) -> Result<()> {
    let mut f = BufWriter::new(File::create(path)?);
    writeln!(f, "== registers at the address error\n{regs}\n")?;
    writeln!(f, "== last instructions (oldest first)")?;
    for e in history.iter().rev().take(10_000).collect::<Vec<_>>().into_iter().rev() {
        match e {
            HistoryEntry::Instruction(i) => {
                let raw: String = i.raw.iter().map(|b| format!("{b:02X}")).collect();
                match i.ea {
                    Some(ea) => writeln!(f, "{:08X}  {raw:<24} ea={ea:08X}", i.pc)?,
                    None => writeln!(f, "{:08X}  {raw}", i.pc)?,
                }
            }
            HistoryEntry::Exception { vector, .. } => writeln!(f, "-- exception, vector address {vector:08X}")?,
            HistoryEntry::Pagefault { address, write } => writeln!(f, "-- page fault {address:08X} write={write}")?,
        }
    }
    writeln!(f, "\n== last A-traps (oldest first)")?;
    for (pc, t) in traps.iter().rev().take(2_000).collect::<Vec<_>>().into_iter().rev() {
        writeln!(f, "{pc:08X}  _{t:04X}")?;
    }
    Ok(())
}

/// The emulated CPU clock, for the profile's header (the report turns
/// sample counts into milliseconds with it).
#[cfg_attr(not(feature = "profiler"), allow(dead_code))]
fn cpu_hz(model: MacModel) -> u64 {
    match model {
        MacModel::SE30 | MacModel::MacIIx | MacModel::MacIIcx => 15_667_200,
        _ => 7_833_600,
    }
}

#[cfg(feature = "profiler")]
fn profile_start(emulator: &mut Emulator, every: u64, stack: u32) {
    emulator.profile_start(every, stack);
}

#[cfg(not(feature = "profiler"))]
fn profile_start(_: &mut Emulator, _: u64, _: u32) {}

/// One line per sample: `S cycles pc sr sp a6 frame...`, each frame
/// `kind:offset:addr[:trap]` (c = a return address after a JSR/BSR, t = a
/// Toolbox trap's return address, o = an OS trap's exception frame),
/// innermost first, then the A6 frame-pointer chain (a = the return
/// address at 4(A6), offset = where that A6 points). Hex throughout
/// except cycles and offsets.
#[cfg(feature = "profiler")]
fn profile_stop(emulator: &mut Emulator, path: &PathBuf, args: &Args, start: u64, now: u64) -> Result<()> {
    use snow_core::emulator::profile::FrameKind;
    let samples = emulator.profile_stop().context("no profile running")?;
    let mut f = BufWriter::new(File::create(path)?);
    writeln!(f, "# snowdrive profile 1")?;
    writeln!(
        f,
        "# model {:?} macii {} cpu_hz {} start {} stop {} samples {}",
        args.model,
        emulator.profile_macii() as u8,
        cpu_hz(args.model),
        start,
        now,
        samples.len()
    )?;
    for s in &samples {
        write!(f, "S {} {:08X} {:04X} {:08X} {:08X}", s.cycles, s.pc, s.sr, s.sp, s.a6)?;
        // Linux fields (patches/snow_core-profiler_linux.patch): raw PC,
        // ISP, CRP table address, task_struct (tools/speed/snow-bench).
        write!(f, " L:{:08X}:{:08X}:{:08X}:{:08X}", s.raw_pc, s.isp, s.crp, s.task)?;
        for fr in &s.frames {
            match fr.kind {
                FrameKind::Call => write!(f, " c:{}:{:X}", fr.offset, fr.addr)?,
                FrameKind::Trap => write!(f, " t:{}:{:X}:{:04X}", fr.offset, fr.addr, fr.trap)?,
                FrameKind::OsTrap => write!(f, " o:{}:{:X}:{:04X}", fr.offset, fr.addr, fr.trap)?,
                FrameKind::A6 => write!(f, " a:{}:{:X}", fr.offset, fr.addr)?,
            }
        }
        writeln!(f)?;
    }
    f.flush()?;
    let mut ram = path.clone().into_os_string();
    ram.push(".ram");
    fs::write(PathBuf::from(ram), emulator.ram_snapshot())?;
    Ok(())
}

#[cfg(feature = "profiler")]
fn count_start(emulator: &mut Emulator, path: &PathBuf) -> Result<()> {
    use snow_core::emulator::pccount::KeyField;
    let mut watches = vec![];
    for line in fs::read_to_string(path)?.lines() {
        let mut w = line.split_whitespace();
        let Some(addr) = w.next() else { continue };
        if addr.starts_with('#') {
            continue;
        }
        let addr = u32::from_str_radix(addr.trim_start_matches("0x"), 16)
            .with_context(|| format!("count: bad address {addr}"))?;
        let mut fields = vec![];
        if let Some(f) = w.next() {
            for name in f.split(',').filter(|n| !n.is_empty() && *n != "-") {
                fields.push(KeyField::parse(name).with_context(|| {
                    format!("count: unknown field {name} (pccount v2: d0-d7 a0-a6 task arg1-arg4)")
                })?);
            }
        }
        if fields.len() > 3 {
            bail!("count: at most three fields per address");
        }
        watches.push((addr, fields));
    }
    emulator.pccount_start(watches);
    Ok(())
}

#[cfg(feature = "profiler")]
fn count_stop(emulator: &mut Emulator, path: &PathBuf) -> Result<()> {
    let (counts, start, end) = emulator.pccount_stop().context("count stop: no count running")?;
    let mut rows: Vec<_> = counts.into_iter().collect();
    rows.sort_by_key(|(k, _)| *k);
    let mut f = BufWriter::new(File::create(path)?);
    writeln!(f, "# cycles {start} {end}")?;
    for ((addr, key), h) in rows {
        writeln!(f, "H {addr:X} {} {:X} {:X} {:X} {} {}", h.n, key[0], key[1], key[2], h.first, h.last)?;
    }
    f.flush()?;
    Ok(())
}

#[cfg(not(feature = "profiler"))]
fn count_start(_: &mut Emulator, _: &PathBuf) -> Result<()> {
    bail!("built without the profiler")
}

#[cfg(not(feature = "profiler"))]
fn count_stop(_: &mut Emulator, _: &PathBuf) -> Result<()> {
    bail!("built without the profiler")
}

#[cfg(feature = "profiler")]
fn write_stats(emulator: &Emulator, path: &PathBuf) -> Result<()> {
    let (st, cycles) = emulator.cpu_stats();
    let mut f = BufWriter::new(File::create(path)?);
    writeln!(f, "cycles {cycles}")?;
    writeln!(f, "crp_loads {}", st.crp_loads)?;
    writeln!(f, "pflushes {}", st.pflushes)?;
    for (v, n) in st.exceptions.iter().enumerate() {
        if *n != 0 {
            writeln!(f, "vector {v} {n}")?;
        }
    }
    f.flush()?;
    Ok(())
}

#[cfg(not(feature = "profiler"))]
fn write_stats(_: &Emulator, _: &PathBuf) -> Result<()> {
    bail!("built without the profiler")
}

#[cfg(feature = "profiler")]
fn serial_push(emulator: &mut Emulator, ch: SccCh, data: &[u8]) {
    emulator.serial_push(ch, data);
}

#[cfg(not(feature = "profiler"))]
fn serial_push(_: &mut Emulator, _: SccCh, _: &[u8]) {}

#[cfg(not(feature = "profiler"))]
fn profile_stop(_: &mut Emulator, _: &PathBuf, _: &Args, _: u64, _: u64) -> Result<()> {
    bail!("built without the profiler")
}

fn main() -> Result<()> {
    let args = parse_args()?;

    // The FIFO: created if missing; a reader thread reopens it after every
    // writer closes, so `echo cmd > fifo` works any number of times.
    if !args.fifo.exists() {
        let ok = std::process::Command::new("mkfifo").arg(&args.fifo).status()?.success();
        if !ok {
            bail!("mkfifo {} failed", args.fifo.display());
        }
    }
    let (line_tx, line_rx) = mpsc::channel::<String>();
    let fifo = args.fifo.clone();
    thread::spawn(move || {
        loop {
            let Ok(f) = File::open(&fifo) else { return };
            for line in BufReader::new(f).lines().map_while(Result::ok) {
                if line_tx.send(line).is_err() {
                    return;
                }
            }
        }
    });
    let mut ack = OpenOptions::new().create(true).append(true).open(&args.ack)?;

    let rom = fs::read(&args.rom).with_context(|| format!("reading {}", args.rom.display()))?;
    let vrom = match &args.vrom {
        Some(p) => Some(fs::read(p).with_context(|| format!("reading {}", p.display()))?),
        None => None,
    };
    let mut extra: Vec<ExtraROMs> = vec![];
    if let Some(v) = &vrom {
        extra.push(match args.model {
            MacModel::SE30 => ExtraROMs::SE30Video(v),
            _ if args.toby => ExtraROMs::Toby(v),
            _ => ExtraROMs::MDC12(v),
        });
    }
    let (mut emulator, frame_recv) = Emulator::new_with_extra(
        &rom,
        &extra,
        args.model,
        None,
        if args.live { MouseMode::RelativeHw } else { MouseMode::Absolute },
        Some(args.ram_mb * 1024 * 1024),
        None,
        false,
        args.shared.clone(),
    )?;
    if let Some(p) = &args.pram {
        emulator.persist_pram(p);
    }
    let cmd = emulator.create_cmd_sender();
    let events = emulator.create_event_recv();
    for (id, path) in &args.scsi {
        cmd.send(EmulatorCommand::ScsiAttachHdd(*id, path.clone()))?;
    }
    if let Some(id) = args.eth {
        cmd.send(EmulatorCommand::ScsiAttachEthernet(id))?;
        cmd.send(EmulatorCommand::EthernetSetLink(id, EthernetLinkType::NAT))?;
    }
    for (ch, port) in &args.serial {
        cmd.send(EmulatorCommand::SerialBridgeEnable(*ch, SerialBridgeConfig::Tcp(*port)))?;
    }
    cmd.send(EmulatorCommand::Run)?;
    cmd.send(EmulatorCommand::SetSpeed(args.speed))?;
    writeln!(ack, "started: {:?}, {} MB, scsi {:?}, eth {:?}", args.model, args.ram_mb, args.scsi, args.eth)?;

    let mut serial_files: Vec<(SccCh, File)> = vec![];
    for (ch, path) in &args.serial_log {
        let f = OpenOptions::new().create(true).append(true).open(path)
            .with_context(|| format!("--serial-log {}", path.display()))?;
        serial_files.push((*ch, f));
    }
    let mut steps: VecDeque<Step> = VecDeque::new();
    let mut wait_until: u64 = 0;
    let mut frame: Option<(u16, u16, Vec<u8>)> = None;
    let mut trap: Option<PathBuf> = None;
    let mut last_now: u64 = 0;
    let mut stopped_regs: Option<String> = None;
    let mut pending_hist: Option<Vec<HistoryEntry>> = None;
    // `dump`: (path, cycle to stop at) while armed, then the path while
    // the stop's status and histories arrive.
    let mut dump_at: Option<(PathBuf, u64)> = None;
    let mut dumping: Option<PathBuf> = None;
    // The stack pointer at a dump's stop, and the RAM pages around it as
    // the stop's status update delivers them (dirty pages only - the
    // active stack always is).
    let mut dump_sp: u32 = 0;
    let mut dump_pages: Vec<(u32, Vec<u8>)> = vec![];
    let mut profile_started_at: u64 = 0;
    let mut last_frame = std::time::Instant::now();
    let mut previous = Vec::new();
    let mut gray = Vec::new();
    loop {
        if let Some(buf) = frame_recv.lock().unwrap().take() {
            let (w, h) = (buf.width(), buf.height());
            let pixels = buf.into_inner();
            // The compact screen is monochrome. Skip identical frames and avoid
            // a PNG encode, disk write and decode for every mouse movement.
            if args.live && (w, h) == (512, 342) && last_frame.elapsed().as_millis() >= 32 {
                last_frame = std::time::Instant::now();
                gray.clear();
                gray.extend(pixels.chunks_exact(4).map(|p| p[0]));
                if gray != previous {
                    let mut out = std::io::stdout().lock();
                    out.write_all(&gray)?;
                    out.flush()?;
                    std::mem::swap(&mut gray, &mut previous);
                }
            }
            frame = Some((w, h, pixels));
        }
        // Drained every pass so the channel cannot grow without bound. Only
        // a breakpoint stop with a `trap` armed is acted on: the core sends
        // Status (running=false) and then the history right after it.
        while let Ok(ev) = events.try_recv() {
            match ev {
                EmulatorEvent::Status(st) => {
                    if !st.running && (trap.is_some() || dumping.is_some()) {
                        stopped_regs = Some(format!("{:#X?}", st.regs));
                        dump_sp = st.regs.isp;
                        dump_pages.clear();
                    }
                }
                EmulatorEvent::Memory((addr, data, _)) if dumping.is_some() => {
                    let end = addr + data.len() as u32;
                    if end > dump_sp && addr < dump_sp.saturating_add(0x2000) {
                        dump_pages.push((addr, data));
                    }
                }
                // The core sends the instruction history BEFORE the A-trap
                // history, so the dump waits for the second.
                EmulatorEvent::SccTransmitData(ch, data) => {
                    for (c, f) in serial_files.iter_mut() {
                        if *c == ch {
                            f.write_all(&data)?;
                        }
                    }
                }
                EmulatorEvent::InstructionHistory(h) => {
                    if stopped_regs.is_some() && (trap.is_some() || dumping.is_some()) {
                        pending_hist = Some(h);
                    }
                }
                EmulatorEvent::SystrapHistory(h) if dumping.is_some() && pending_hist.is_some() => {
                    let path = dumping.take().unwrap();
                    let hist = pending_hist.take().unwrap();
                    let traps: Vec<(u32, u16)> = h.iter().map(|t| (t.pc, t.trap)).collect();
                    let regs = stopped_regs.take().unwrap_or_default();
                    write_trap_dump(&path, &regs, &hist, &traps)?;
                    {
                        // The stack from SP upwards, longword by longword:
                        // return addresses into the application are what
                        // say which call is underneath.
                        let mut f = OpenOptions::new().append(true).open(&path)?;
                        writeln!(f, "\n== stack from {:08X}", dump_sp)?;
                        dump_pages.sort_by_key(|(a, _)| *a);
                        for (a, d) in &dump_pages {
                            let mut off = 0usize;
                            while off + 4 <= d.len() {
                                let at = *a + off as u32;
                                if at >= dump_sp && at < dump_sp + 0x800 {
                                    writeln!(f, "{:08X}  {:02X}{:02X}{:02X}{:02X}", at, d[off], d[off + 1], d[off + 2], d[off + 3])?;
                                }
                                off += 4;
                            }
                        }
                    }
                    writeln!(ack, "dumped: {}", path.display())?;
                    ack.flush()?;
                    cmd.send(EmulatorCommand::SetInstructionHistory(false))?;
                    cmd.send(EmulatorCommand::SetSystrapHistory(false))?;
                    cmd.send(EmulatorCommand::Run)?;
                }
                EmulatorEvent::SystrapHistory(h) => {
                    if let (Some(path), Some(hist)) = (&trap, pending_hist.take()) {
                        let traps: Vec<(u32, u16)> = h.iter().map(|t| (t.pc, t.trap)).collect();
                        let regs = stopped_regs.take().unwrap_or_default();
                        write_trap_dump(path, &regs, &hist, &traps)?;
                        writeln!(ack, "trapped: address error, dump in {}", path.display())?;
                        ack.flush()?;
                        trap = None;
                        cmd.send(EmulatorCommand::ToggleBreakpoint(Breakpoint::ExceptionVector(0x0C)))?;
                        cmd.send(EmulatorCommand::Run)?;
                    }
                }
                _ => {}
            }
        }
        while let Ok(line) = line_rx.try_recv() {
            if let Err(e) = expand(&line, &mut steps) {
                writeln!(ack, "error: {line}: {e:#}")?;
            }
        }

        let now = emulator.get_cycles() as u64;
        // A reset starts the cycle count again from zero; a wait begun
        // before it would otherwise never end.
        if now < last_now {
            wait_until = now + wait_until.saturating_sub(last_now);
        }
        last_now = now;
        if let Some((_, at)) = &dump_at {
            if now >= *at {
                let (path, _) = dump_at.take().unwrap();
                dumping = Some(path);
                cmd.send(EmulatorCommand::Stop)?;
            }
        }
        while now >= wait_until {
            let Some(step) = steps.pop_front() else { break };
            match step {
                Step::Relative(relx, rely) => cmd.send(EmulatorCommand::MouseUpdateRelative { relx, rely, btn: None })?,
                Step::Mouse(_, _) if args.live => writeln!(ack, "error: use rel DX DY in live mode")?,
                Step::Mouse(x, y) => cmd.send(EmulatorCommand::MouseUpdateAbsolute { x, y })?,
                Step::Button(b) => cmd.send(EmulatorCommand::MouseUpdateRelative { relx: 0, rely: 0, btn: Some(b) })?,
                Step::KeyDown(c) => cmd.send(EmulatorCommand::KeyEvent(KeyEvent::KeyDown(c, Keymap::Universal)))?,
                Step::KeyUp(c) => cmd.send(EmulatorCommand::KeyEvent(KeyEvent::KeyUp(c, Keymap::Universal)))?,
                Step::Wait(ms) => wait_until = now + ms * (cpu_hz(args.model) / 1000), // apple-linux: per-model clock
                Step::Shot(path) => match &frame {
                    Some((w, h, rgba)) => {
                        if let Err(e) = write_png(&path, *w, *h, rgba) {
                            writeln!(ack, "error: shot {}: {e:#}", path.display())?;
                        }
                    }
                    None => writeln!(ack, "error: shot {}: no frame yet", path.display())?,
                },
                Step::State(path) => cmd.send(EmulatorCommand::SaveState(path, None))?,
                Step::Speed(s) => cmd.send(EmulatorCommand::SetSpeed(s))?,
                Step::Reset => cmd.send(EmulatorCommand::Reset)?,
                Step::Trap(path) => {
                    // Vector 3's address, $0C: what the core matches on.
                    cmd.send(EmulatorCommand::SetInstructionHistory(true))?;
                    cmd.send(EmulatorCommand::SetSystrapHistory(true))?;
                    cmd.send(EmulatorCommand::ToggleBreakpoint(Breakpoint::ExceptionVector(0x0C)))?;
                    trap = Some(path);
                }
                Step::Dump(path) => {
                    cmd.send(EmulatorCommand::SetInstructionHistory(true))?;
                    cmd.send(EmulatorCommand::SetSystrapHistory(true))?;
                    // Long enough to fill the history with whatever the
                    // guest is doing now.
                    dump_at = Some((path, now + 50 * CYCLES_PER_MS));
                }
                Step::ProfileStart(every, stack) => {
                    profile_start(&mut emulator, every, stack);
                    profile_started_at = now;
                }
                Step::ProfileStop(path) => {
                    if let Err(e) = profile_stop(&mut emulator, &path, &args, profile_started_at, now) {
                        writeln!(ack, "error: profile stop {}: {e:#}", path.display())?;
                    }
                }
                Step::Quit => {
                    writeln!(ack, "ok: quit")?;
                    cmd.send(EmulatorCommand::Quit)?;
                    return Ok(());
                }
                Step::Clock => writeln!(ack, "clock: {now}")?,
                Step::Stats(path) => {
                    if let Err(e) = write_stats(&emulator, &path) {
                        writeln!(ack, "error: stats {}: {e:#}", path.display())?;
                    }
                }
                Step::Serial(ch, bytes) => serial_push(&mut emulator, ch, &bytes),
                Step::CountStart(path) => {
                    if let Err(e) = count_start(&mut emulator, &path) {
                        writeln!(ack, "error: count start {}: {e:#}", path.display())?;
                    }
                }
                Step::CountStop(path) => {
                    if let Err(e) = count_stop(&mut emulator, &path) {
                        writeln!(ack, "error: count stop {}: {e:#}", path.display())?;
                    }
                }
                Step::Ack(line) => {
                    writeln!(ack, "ok: {line}")?;
                    ack.flush()?;
                }
            }
        }
        if args.hold && steps.is_empty() && now >= wait_until && dump_at.is_none() && dumping.is_none() {
            thread::sleep(std::time::Duration::from_millis(1));
            continue;
        }
        emulator.tick(1, ())?;
    }
}
