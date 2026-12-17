#show raw.where(block: true): it => block(breakable: false, width: 100%, fill: luma(245), inset: 6pt, radius: 3pt, it)
// A table may continue on the next page (one taller than a page would
// otherwise run off its bottom); its header row repeats.
#show figure.where(kind: table): set block(breakable: true)
#set table(
  inset: (x: 4pt, y: 2.5pt),
  stroke: 0.4pt + luma(175),
  fill: (col, row) => if row == 0 { luma(228) } else if calc.even(row) { luma(248) } else { white },
)
#show table: it => block(width: 100%, breakable: true, {
  set text(size: 7.5pt)
  set par(justify: false, leading: 0.42em)
  // Code words over 20 characters (flags, paths) may break after
  // - _ = / . : , instead of running out of their cell; shorter ones are
  // left whole (a break point is an invisible character in copied text).
  show raw.where(block: false): r => {
    show regex("[^ ]{21,}"): w => w.text.replace(regex("[-_=/.:,]"), m => m.text + "\u{200B}")
    r
  }
  it
})
#show table.cell: set align(left)
