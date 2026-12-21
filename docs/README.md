---
title: "Documentation sources and PDF build tooling"
subtitle: "Markdown documentation, figure generators, style template and PDF pipeline"
date: "21 December 2026"
---

# Documentation sources and PDF build tooling

## What this folder contains

This directory holds the long-form Markdown reference documents
(`ABSTRACT.md`, `ABSTRACT_explained.md`, `TLB-SMMU-MIXT.md`, `new_app.md`,
`dynamic_design.md`, `libraries.md`, `psram_flash_apps_design.md`,
`code_vmem_plain_english.md`, and profile/build references), the shared PDF
style template `pdf-style.typ`, the figure generators under `figures/`, and
the build script `build-pdf.sh`.

## Why it exists

The project has complex hardware/software contracts: dual-root SMP, guest
supervisors, software MMU/TLB paging, the Flash app store, code-VMEM paging
and overlays. Keeping Markdown sources next to the code and rendering styled
PDFs from the same source gives readers searchable, printable references
without maintaining two copies of the text.

## How to use it

Run `sh docs/build-pdf.sh` from the project root (or `docs/`). It regenerates
the SVG figures, renders Graphviz diagrams, and invokes Pandoc with Typst and
`pdf-style.typ` for the root documents, `docs/*.md`, and every
`README.md` in code subfolders. Edit the Markdown source, keep set
addresses/sizes/test counts consistent with the current build, and rebuild
rather than editing generated `.pdf` files by hand.
