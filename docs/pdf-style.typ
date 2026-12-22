// ---------------------------------------------------------------------------
// RP2350-UnixMixt documentation — polished Pandoc/Typst template
// ---------------------------------------------------------------------------
#let ink      = rgb("#12263A")
#let teal     = rgb("#0E7C86")
#let teal-dk  = rgb("#0A5D66")
#let teal-lt  = rgb("#E8F4F5")
#let amber    = rgb("#B45309")
#let amber-lt = rgb("#FDF4E7")
#let muted    = rgb("#5A6B7B")
#let border   = rgb("#D5DFE8")
#let wash     = rgb("#F6F9FB")
#let blue     = rgb("#2F6690")
#let blue-lt  = rgb("#F2F7FB")
#let blue-bd  = rgb("#CBDCEA")
#let project-tag = "RP2350-UNIXMIX · TECHNICAL REFERENCE"
#let project-name = "RP2350-UnixMixt dyn"
#let footer-left = "Technical documentation"
#let cover-kicker = "MEMORY · CODE · STORAGE"

#set document(title: [$title$], author: "RP2350-UnixMixt")

#set text(font: "Noto Sans", size: 9.6pt, fill: ink, lang: "en")

// Horizontal rule helper used by Pandoc horizontal rules
#let divider() = line(length: 100%, stroke: 0.5pt + border)

// Inline code chips
#show raw.where(block: false): it => box(
  fill: rgb("#EDF3F7"),
  inset: (x: 1.6pt, y: 0.25pt),
  outset: (y: 0.7pt),
  radius: 1.5pt,
  {
    set text(font: "Noto Sans Mono", size: 0.84em, fill: rgb("#0B4F5A"))
    show regex("[^ ]{15,}"): w => w.text.replace(regex("[-_=/.:,]"), m => m.text + "\u{200B}")
    it
  }
)

// Cover page (full bleed)
#set page(width: 210mm, height: 297mm, margin: 0pt)

#block(width: 100%, height: 297mm, fill: gradient.linear(rgb("#0A1B2D"), rgb("#10344D"), rgb("#0B2638"), angle: 145deg), {
  place(top + right, dx: 18mm, dy: -26mm, circle(radius: 62mm, fill: rgb("#0E7C86").transparentize(78%)))
  place(top + right, dx: 44mm, dy: 20mm, circle(radius: 34mm, stroke: 0.8pt + rgb("#52B8BE").transparentize(55%), fill: none))
  place(bottom + left, dx: -32mm, dy: 38mm, circle(radius: 55mm, fill: rgb("#0E7C86").transparentize(84%)))
  place(bottom + right, dx: 20mm, dy: -14mm, polygon(fill: rgb("#52B8BE").transparentize(85%), (0mm, 52mm), (58mm, 0mm), (58mm, 58mm)))
  place(bottom + left, dx: 0mm, dy: 0mm, rect(width: 210mm, height: 3.2mm, fill: teal))

  pad(left: 22mm, right: 22mm, top: 25mm, bottom: 22mm)[
    #text(fill: rgb("#7FD2D7"), size: 9pt, weight: 600, tracking: 1.6pt)[#project-tag]
    #v(6mm)
    #text(fill: white, size: 27pt, weight: 700, tracking: -0.25pt)[$if(title)$$title$$else$Technical Reference$endif$]
    #v(3.5mm)
    #line(length: 42mm, stroke: 1.6pt + rgb("#52B8BE"))
    #v(3.5mm)
    $if(subtitle)$
    #text(fill: rgb("#C8D8E6"), size: 12pt, weight: 400)[$subtitle$]
    #v(2mm)
    $endif$
    $if(date)$
    #text(fill: rgb("#9FB6C9"), size: 8.8pt)[$date$]
    $endif$

    #v(1fr)

    #block(width: 100%)[
      #grid(columns: (1fr, 1fr), column-gutter: 5mm, row-gutter: 5mm,
        ..(
          ("256 MB", "VRAM virtual window", "Software-emulated via Soft-TLB and two-level page tables"),
          ("12 MB", "Flash app store", "Relocatable apps streamed once, then executed natively in place"),
          ("XIP", "Code in flash", "Apps and libraries wait on the SD card; linked into flash at exec"),
          ("2-tier", "PSRAM + microSD swap", "Hot pages in PSRAM first; cold pages spill to raw microSD"),
        ).map(((head, label, desc)) => {
          block(width: 100%, height: 38mm, fill: rgb("#FFFFFF").transparentize(93%), stroke: 0.5pt + rgb("#7FD2D7").transparentize(68%), radius: 2.5mm, inset: 6mm)[
            #set par(leading: 0.44em)
            #text(fill: rgb("#7FD2D7"), size: 17pt, weight: 700)[#head]
            #v(1.2mm)
            #text(fill: white, size: 9.2pt, weight: 600)[#label]
            #v(1mm)
            #text(fill: rgb("#B7C9D9"), size: 7.7pt)[#desc]
          ]
        })
      )
    ]

    #v(1fr)

    #grid(columns: (1fr, auto), align: (left + bottom, right + bottom),
      text(fill: rgb("#9FB6C9"), size: 8.4pt)[Technical reference · #project-name],
      text(fill: rgb("#7FD2D7"), size: 8.4pt, weight: 600)[#cover-kicker]
    )
  ]
})

// Main document pages
#set page(
  width: 210mm,
  height: 297mm,
  margin: (x: 21mm, top: 24mm, bottom: 20mm),
  header-ascent: 33%,
  footer-descent: 33%,
  header: context {
    if counter(page).get().first() > 1 {
      set text(size: 7.4pt, fill: muted, weight: 500)
      block(width: 100%)[
        #grid(columns: (1fr, auto),
          text(fill: teal-dk, weight: 600)[#project-name],
          [$if(title)$$title$$else$Technical reference$endif$]
        )
        #v(-1.5pt)
        #line(length: 100%, stroke: 0.5pt + border)
      ]
    }
  },
  footer: context {
    if counter(page).get().first() > 1 {
      set text(size: 7.4pt, fill: muted)
      block(width: 100%)[
        #line(length: 100%, stroke: 0.5pt + border)
        #v(-1.5pt)
        #grid(columns: (1fr, auto),
          [#footer-left],
          [Page #counter(page).display() / #counter(page).final().first()]
        )
      ]
    }
  }
)

#set par(leading: 0.68em, spacing: 0.95em, justify: false)
#set list(indent: 2pt, body-indent: 4.5pt, spacing: 0.5em)
#set enum(indent: 2pt, body-indent: 4.5pt, spacing: 0.55em)

// Block code
#show raw.where(block: true): it => block(
  width: 100%, fill: wash, inset: 8pt, radius: 2pt,
  stroke: (left: 1.5pt + teal), it
)

// Headings
#set heading(numbering: none)

#show heading.where(level: 1): it => {
  block(above: 6pt, below: 12pt, width: 100%)[
    #line(length: 100%, stroke: 0.5pt + border)
    #v(1mm)
    #grid(columns: (auto, 1fr), column-gutter: 7pt, align: (left + horizon, left + horizon),
      box(width: 2.2mm, height: 8.5mm, radius: 1mm, fill: teal),
      text(size: 18pt, weight: 700, fill: ink, tracking: -0.15pt, it.body)
    )
  ]
}

#show heading.where(level: 2): it => block(above: 13pt, below: 5pt, {
  grid(columns: (2.8mm, 1fr), column-gutter: 2mm, align: (left + horizon, left + horizon),
    box(width: 2.8mm, height: 4.4mm, radius: 0.8mm, fill: teal),
    text(size: 10.6pt, weight: 700, fill: teal-dk, it.body)
  )
})

#show heading.where(level: 3): it => block(above: 9pt, below: 3pt,
  text(size: 9.8pt, weight: 700, fill: amber, it.body)
)

#show heading.where(level: 4): it => block(above: 7pt, below: 2pt,
  text(size: 9pt, weight: 700, fill: muted, it.body)
)

// Block quotes become styled note callouts
#show quote.where(block: true): it => block(
  width: 100%, breakable: true, fill: blue-lt, radius: 1.8mm,
  stroke: (left: 2pt + blue, rest: 0.4pt + blue-bd),
  inset: (left: 9pt, right: 9pt, top: 5pt, bottom: 5pt),
  {
    set par(leading: 0.56em, spacing: 0.6em, justify: false)
    text(size: 8.9pt, it.body)
  }
)

// Inline links and small emphasis
#show link: set text(fill: teal-dk)

// Tables
#show figure.where(kind: table): set block(breakable: true)
#show figure.where(kind: table): set figure.caption(position: top)
#show figure.caption: set text(size: 8pt, fill: muted)
#show figure.where(kind: image): set block(breakable: true)
#set table(
  inset: (x: 4pt, y: 2.5pt),
  stroke: 0.4pt + border,
  fill: (col, row) => if row == 0 { rgb("#E4F1F3") } else if calc.even(row) { rgb("#F7FAFC") } else { white },
)
#show table: it => block(width: 100%, breakable: true, {
  set text(size: 7.8pt)
  set par(justify: false, leading: 0.44em)
  show raw.where(block: false): r => {
    show regex("[^ ]{21,}"): w => w.text.replace(regex("[-_=/.:,]"), m => m.text + "\u{200B}")
    r
  }
  it
})
#show table.cell: set align(left)
#show table.header: set text(weight: 700)

// Outline / contents
$if(toc)$
#show outline.entry: set text(size: 9pt)
#show outline.entry: set par(leading: 0.5em)
#outline(title: [Contents], depth: $toc-depth$)
#pagebreak()
$endif$

// ---------------------------------------------------------------------------
// BODY
// ---------------------------------------------------------------------------
$body$
