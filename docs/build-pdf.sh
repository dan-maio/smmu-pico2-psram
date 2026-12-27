#!/bin/sh
# Rebuild figures and polished PDFs from the Markdown documentation.
# Needs: python3, graphviz (dot), pandoc >= 3.1 and Typst 0.14+.
set -e
cd "$(dirname "$0")" || exit 1
DOCS=$(pwd)
ROOT=$(cd .. && pwd)
TPL="$DOCS/pdf-style.typ"

# Figures: docs/figures/*.svg and Graphviz diagrams/*.dot.
cd "$DOCS" || exit 1
python3 figures/make-figures.py
for f in "$ROOT"/diagrams/*.dot; do dot -Tsvg "$f" -o "${f%.dot}.svg"; done

pandoc_doc ()
{
  # $1 = Markdown input, $2 = PDF output (paths relative to current directory)
  pandoc "$1" -o "$2" --from=markdown --pdf-engine=typst \
    --template="$TPL" --toc --toc-depth=2 \
    --resource-path=".:$DOCS:$ROOT"
}

# docs/*.md
cd "$DOCS" || exit 1
for doc in ABSTRACT ABSTRACT_explained TLB-SMMU-MIXT new_app cpp_apps_design elf_combinations psram_flash_apps_design libraries dynamic_design big_code_and_data test_apps shared_libraries_explained tlb_smmu_monitor_guests; do
  pandoc_doc "$doc.md" "$doc.pdf"
done

# Root-level project documents
cd "$ROOT" || exit 1
for doc in README summary example execution_steps PIC scl-static patches scl-tlb-smmu-synt; do
  pandoc_doc "$doc.md" "$doc.pdf"
done

# Per-directory README.md -> README.pdf for every code subfolder
cd "$ROOT" || exit 1
for md in $(find . \( -path './build' -o -path './xpacks' -o -path './.git' \) -prune -o -type f -name README.md -print | sort); do
  [ "$md" = "./README.md" ] && continue
  dir=$(dirname "$md")
  cd "$ROOT/$dir" || exit 1
  pandoc_doc README.md README.pdf
done
