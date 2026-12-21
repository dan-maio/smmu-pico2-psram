---
title: "Public include directory for libtlb_smmu"
subtitle: "Directory boundary between public MMU headers and internal sources"
date: "21 December 2026"
---

# Public include directory for libtlb_smmu

## What this folder contains

This parent directory groups the public headers under `tlb_smmu/`. Code
outside the library should include `<tlb_smmu/tlb_smmu.h>`,
`<tlb_smmu/code_vmem.h>`, etc. rather than reaching into `src/`.

## Why it exists

Keeping a clean public header boundary lets the kernel, backends, tests and
ports share the same API definitions while `src/` retains private structures
and helper prototypes in `tlb_internal.h`.

## How to use it

Add headers here only when they are part of the public integration surface;
keep implementation details private. See the `tlb_smmu/` subfolder README
for the individual header roles.
