-- Copland MAME test helper (GPL-2.0-or-later).
-- SNAP_EVERY: screen snapshot every N emulated seconds (0 = off).
-- PC_EVERY:   print the 68040 PC every N emulated seconds (0 = off).
-- ADB_KICK=1: release the Quadra ROM's ADB-init wait loop, for runs with a
--             stand-in (non-Apple) ADB transceiver ROM that never answers.
local snap_every = tonumber(os.getenv("SNAP_EVERY") or "10")
local pc_every = tonumber(os.getenv("PC_EVERY") or "0")
local kick = os.getenv("ADB_KICK") == "1"
local next_snap, next_pc = snap_every, pc_every
local cpu = manager.machine.devices[":maincpu"]
local mem = cpu.spaces["program"]
local kicks = 0
boot_sub = emu.add_machine_frame_notifier(function()
  local t = manager.machine.time:as_double()
  if snap_every > 0 and t >= next_snap then
    manager.machine.video:snapshot()
    print(string.format("snap at %.1f s", t))
    next_snap = next_snap + snap_every
  end
  local pc = cpu.state["PC"].value
  if pc_every > 0 and t >= next_pc then
    print(string.format("t=%.1f PC=%08X", t, pc))
    next_pc = next_pc + pc_every
  end
  if kick and pc >= 0x4080A870 and pc <= 0x4080A876 then
    local a = cpu.state["A3"].value + 0x15D
    mem:write_u8(a, mem:read_u8(a) & 0xDF)
    kicks = kicks + 1
    if kicks <= 5 then print(string.format("t=%.1f ADB kick at %08X", t, a)) end
  end
end)
