---
title: "Documentation figure generators"
subtitle: "Python/SVG drawing scripts for memory maps, layouts and workflow diagrams"
date: "21 December 2026"
---


# Documentation figure generators

## What this folder contains

`make-figures.py` is a standard-library Python script that draws the SVG
memory maps, virtual-address bit split, slot layouts and SD layout used by
the documentation. The resulting `docs/figures/*.svg` files are
tracked and included by the Markdown documents. The Python scripts draw deterministic SVG figures for SRAM/Flash/PSRAM layouts, virtual-address splits, slot maps and the SD layout using only the standard library, and render the `*.dot` flow charts of this folder with Graphviz `dot`; `app-load-link-run-workflow.svg` is a tracked figure with no generator. The generated SVGs are consumed by the Markdown documents.

The current implementation files in this folder are `make-figures.py`. These are host-side build, documentation and provisioning helpers rather than code linked into the RP2350 firmware. They run during configure/build, documentation generation or card preparation, so a change here can affect every image or rendered page even though it never appears in a symbol table.

## Why it exists

Figures such as the SRAM map, Flash/app-store layout and PSRAM reference map
must track the current build sizes and addresses. Generating them from a
script makes updates repeatable and keeps the diagrams aligned with the
configuration and linker layout. Diagrams that quote addresses, frame counts or image ends go stale quickly, so generating them from a script makes updates reviewable and repeatable; keeping the scripts beside the figures also documents why each box is positioned as shown.

Keeping generation and validation in scripts avoids duplicating constants and flag lists across profiles and keeps printable documentation reproducible. Failures should surface early at configure/build time or regenerated figures, not as a silently mismatched header or stale PDF.

## How to use it

Run `python3 docs/figures/make-figures.py` or simply run `sh docs/build-pdf.sh`, which regenerates figures
before rendering PDFs. Update the text/coordinates in the script when the
layout changes, then inspect the regenerated SVG and PDF. No third-party
Python packages are required, but Graphviz `dot` is: the script renders the
`*.dot` files of this folder itself; the PDF script renders `diagrams/*.dot`. Run the scripts directly or let `docs/build-pdf.sh` run them before Pandoc; after changing a layout, inspect the regenerated SVG and PDF pages rather than editing SVG files manually.

Edit the source of truth (JSON, script or Markdown), regenerate through the normal build/PDF/script command, and verify the generated output and affected tests rather than patching generated files. Commit source changes together with regenerated artifacts that are tracked.
