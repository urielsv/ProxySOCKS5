// Adapted from pandoc's default Typst template (`pandoc -D typst`),
// dual-licensed GPL-2.0-or-later / BSD-3-Clause.
// https://github.com/jgm/pandoc

#set terms(hanging-indent: 1.5em)
#set table(inset: 6pt)
#show table: set block(breakable: true)
// pandoc wraps every table in a figure, and figures do not break across pages by default.
#show figure.where(kind: table): set block(breakable: true)

#show figure.where(kind: table): set figure.caption(position: top)
#show figure.where(kind: image): set figure.caption(position: bottom)

$if(highlighting-definitions)$
$highlighting-definitions$
$endif$

#set page(paper: "a4", numbering: "1", margin: (x: 2cm, y: 2.2cm))
#set text(font: ("Libertinus Serif",), size: 11pt, lang: "es")
#show raw: set text(font: ("DejaVu Sans Mono",), size: 0.9em)
#set par(justify: true, leading: 0.65em)
#set heading(numbering: none)

#align(center)[
  #text(weight: "bold", size: 1.6em)[$title$]
  $if(subtitle)$
  #parbreak()
  #text(weight: "bold", size: 1.2em)[$subtitle$]
  $endif$
  #v(1.4em)
  $if(course)$
  $course$ \
  $endif$
  $if(term)$
  $term$ \
  $endif$
  $if(group)$
  Grupo $group$ \
  $endif$
  $if(delivery)$
  $delivery$
  $endif$
  #v(1.2em)
  #table(
    columns: (1fr, auto),
    align: (left, left),
    table.header([*Nombre*], [*Legajo*]),
    $for(members)$
    [$members.name$], [$members.id$],
    $endfor$
  )
  $if(date)$
  #v(1em)
  $date$
  $endif$
]
#pagebreak()

$body$
