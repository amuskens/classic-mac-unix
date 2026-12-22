#!/bin/sh
# mkdocs.sh - make the documents in desktop/tests/docs that test_doc reads.
# Needs macOS (textutil) and pandoc: two writers of each format that share
# no code. The results are committed, so the tests need neither.
#   sh desktop/tools/mkdocs.sh desktop/tests/docs
set -e
out=${1:?usage: mkdocs.sh DIR}
tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT

long="Lines that are longer than the window is wide are broken between words, and a document viewer has to do that for every paragraph each time the window changes its width, so this paragraph goes on for a while about nothing in particular until it is long enough to need several lines in any window."

cat > "$tmp/sample.html" <<HTML
<html><head><meta charset="utf-8"><title>Sample</title></head><body>
<h1>Preview test document</h1>
<p>The first paragraph has plain words, <b>bold words</b> and plain words again.</p>
<p>Accents: café, naïve, Ærø, señor, Zürich. Quotes: “double” and ‘single’. Dashes: en – em —. Symbols: € • … ™ ©</p>
<p>Beyond MacRoman: Dvořák, Łódź, 10 × 4.</p>
<table><tr><td>Cell A1</td><td>Cell B1</td></tr><tr><td>Cell A2</td><td>Cell B2</td></tr></table>
<ul><li>First item</li><li>Second item</li></ul>
<p>$long</p>
<p>The last line.</p>
</body></html>
HTML

{
	echo '<html><head><meta charset="utf-8"></head><body>'
	i=1
	while [ $i -le 150 ]; do
		echo "<p>Paragraph $i of the long document. $long</p>"
		i=$((i + 1))
	done
	echo '<p>The last line.</p></body></html>'
} > "$tmp/long.html"

echo '<html><body><p>Plain ASCII only.</p><p>The last line.</p></body></html>' > "$tmp/ascii.html"

for f in rtf doc docx odt; do
	textutil -convert $f -output "$out/sample.textutil.$f" "$tmp/sample.html"
done
textutil -convert doc -output "$out/long.textutil.doc" "$tmp/long.html"
textutil -convert docx -output "$out/long.textutil.docx" "$tmp/long.html"
textutil -convert doc -output "$out/ascii.textutil.doc" "$tmp/ascii.html"
for f in rtf docx odt; do
	pandoc -s -f html -t $f -o "$out/sample.pandoc.$f" "$tmp/sample.html"
done
python3 "$(dirname "$0")/mkdocs_word.py" "$out"
