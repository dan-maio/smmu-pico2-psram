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
tracked and included by the Markdown documents.

## Why it exists

Figures such as the SRAM map, Flash/app-store layout and PSRAM reference map
must track the current build sizes and addresses. Generating them from a
script makes updates repeatable and keeps the diagrams aligned with the
configuration and linker layout.

## How to use it

Run `python3 docs/figures/make-figures.py` (and the workflow scripts when
present) or simply run `sh docs/build-pdf.sh`, which regenerates figures
before rendering PDFs. Update the text/coordinates in the script when the
layout changes, then inspect the regenerated SVG and PDF. No third-party
Python packages are required; diagrams using Graphviz are rendered separately
by the PDF script.
