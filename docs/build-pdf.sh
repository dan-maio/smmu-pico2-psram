#!/bin/sh
# Rebuild PDFs from Markdown docs (needs pandoc >= 3.1 and typst).
set -e
cd "$(dirname "$0")" || exit 1
for doc in ABSTRACT SOFTWARE-MMU RP2350-PIZERO-APP PICO2-STANDARD-APP RP2350-PIZERO-SDSWAP TLB-SMMU TLB-SMMU-MIXT; do
  pandoc "$doc.md" -o "$doc.pdf" --pdf-engine=typst --toc \
    -V papersize=a4 -V margin.x=2cm -V margin.y=2cm -V fontsize=10pt \
    -V mainfont="DejaVu Sans" -V codefont="DejaVu Sans Mono" -H pdf-style.typ
done
