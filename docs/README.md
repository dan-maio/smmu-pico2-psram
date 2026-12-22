---
title: "Documentation sources and PDF build tooling"
subtitle: "Markdown documentation, figure generators, style template and PDF pipeline"
date: "22 December 2026"
---


# Documentation sources and PDF build tooling

## What this folder contains

This directory holds the long-form Markdown reference documents
(`ABSTRACT.md`, `ABSTRACT_explained.md`, `TLB-SMMU-MIXT.md`, `new_app.md`,
`dynamic_design.md`, `libraries.md`, `psram_flash_apps_design.md`,
`code_vmem_plain_english.md`, and profile/build references), plus the
authoritative code-VMEM design/status in the root `code-vmem-smmu.md` and
the per-code-folder `README.md` guides. Every document describing memory,
loading, libraries or app development includes the current code-treatment
implementation: normal Flash-XIP streamed code, `UNIX_CODE_IN_SRAM`
whole-app SRAM execution, `UNIX_CODE_PAGED` demand-paged code in the 512 KB
PSRAM arena with Flash-backed CRC manifests/LRU eviction, and Level-2A
`UNIX_CODE_OVERLAY` swapping through a fixed window. The directory also
contains the shared PDF style template `pdf-style.typ`, the figure
generators under `figures/`, and the build script `build-pdf.sh`. The directory contains the human-facing design documents, the shared Typst style template, figure-generation entry points and the PDF pipeline; each PDF is rendered from Markdown rather than maintained separately.

The current implementation files in this folder are `build-pdf.sh`. These are host-side build, documentation and provisioning helpers rather than code linked into the RP2350 firmware. They run during configure/build, documentation generation or card preparation, so a change here can affect every image or rendered page even though it never appears in a symbol table.

## Why it exists

The project has complex hardware/software contracts: dual-root SMP, guest
supervisors, software MMU/TLB paging, the Flash app store, code-VMEM paging
and overlays. Keeping Markdown sources next to the code and rendering styled
PDFs from the same source gives readers searchable, printable references
without maintaining two copies of the text. The system has many non-obvious hardware contracts (dual-root switching, software MMU/TLB, Flash app store, code-VMEM paging and overlays), so a single source of Markdown truth plus automated styling keeps explanations, diagrams and printable references consistent with the implementation.

Keeping generation and validation in scripts avoids duplicating constants and flag lists across profiles and keeps printable documentation reproducible. Failures should surface early at configure/build time or regenerated figures, not as a silently mismatched header or stale PDF.

## How to use it

Run `sh docs/build-pdf.sh` from the project root (or `docs/`). It regenerates
the SVG figures, renders Graphviz diagrams, and invokes Pandoc with Typst and
`pdf-style.typ` for the root documents, `docs/*.md`, and every
`README.md` in code subfolders. Edit the Markdown source, keep set
addresses/sizes/test counts consistent with the current build, and rebuild
rather than editing generated `.pdf` files by hand. Edit the Markdown source, update figures when layout or addresses change, run `sh docs/build-pdf.sh` to regenerate every PDF (including subfolder READMEs), inspect pages/TOC, and commit both source and generated PDF.

Edit the source of truth (JSON, script or Markdown), regenerate through the normal build/PDF/script command, and verify the generated output and affected tests rather than patching generated files. Commit source changes together with regenerated artifacts that are tracked.
