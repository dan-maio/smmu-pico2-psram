#!/bin/sh
# Rebuild the figures and the PDFs from the Markdown docs (needs python3,
# graphviz, pandoc >= 3.1 and typst).
set -e
cd "$(dirname "$0")" || exit 1
ROOT=$(cd .. && pwd)
# The figures (docs/figures/*.svg): drawn by make-figures.py, flow charts by Graphviz (dot).
python3 figures/make-figures.py
# Graphviz flow charts in diagrams/ (some diagrams/*.svg are drawn separately).
for f in "$ROOT"/diagrams/*.dot; do dot -Tsvg "$f" -o "${f%.dot}.svg"; done

pandoc_doc ()
{
  pandoc "$1" -o "$2" --pdf-engine=typst --toc \
    -V papersize=a4 -V margin.x=2cm -V margin.y=2cm -V fontsize=10pt \
    -V mainfont="DejaVu Sans" -V codefont="DejaVu Sans Mono" -H "$3"
}

for doc in ABSTRACT ABSTRACT_explained TLB-SMMU-MIXT new_app cpp_apps_design \
           elf_combinations psram_flash_apps_design libraries dynamic_design; do
  pandoc_doc "$doc.md" "$doc.pdf" pdf-style.typ
done
# The project README and the other root-level documents.
pandoc_doc "$ROOT/README.md" "$ROOT/README.pdf" pdf-style.typ
(
  cd "$ROOT" || exit 1
  for doc in summary example execution_steps PIC scl-tlb-smmu-synt code-vmem-smmu; do
    pandoc_doc "$doc.md" "$doc.pdf" docs/pdf-style.typ
  done
)
