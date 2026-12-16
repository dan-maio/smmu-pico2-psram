#show raw.where(block: true): it => block(breakable: false, width: 100%, fill: luma(245), inset: 6pt, radius: 3pt, it)
#show figure.where(kind: table): set block(breakable: false)
#set table(
  inset: (x: 4pt, y: 2.5pt),
  stroke: 0.4pt + luma(175),
  fill: (col, row) => if row == 0 { luma(228) } else if calc.even(row) { luma(248) } else { white },
)
#show table: it => block(width: 100%, breakable: false, {
  set text(size: 7.5pt)
  set par(justify: false, leading: 0.42em)
  it
})
#show table.cell: set align(left)
