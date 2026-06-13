#figure(
  align(center)[#table(
    columns: (12.06%, 13.36%, 24.03%, 50.55%),
    align: (center,center,center,center,),
    table.header(table.cell(align: center)[BN], table.cell(align: center)[Section], table.cell(align: center)[Student
      ID], table.cell(align: center)[اسم الطالب],),
    table.hline(),
    table.cell(align: center)[#strong[600];], table.cell(align: center)[#strong[5];], table.cell(align: center)[#strong[33789];], table.cell(align: center)[#strong[أحمد
    محمد أبوالمفهومية];],
    table.cell(align: center)[], table.cell(align: center)[], table.cell(align: center)[], table.cell(align: center)[#strong[سمير
    محمد أبوالمفهومية];],
  )]
  , kind: table
  )

#strong[Important Note: Maximum document length is 5 pages.]

= System Design
<system-design>
Here provide overview of your project design. List the main structures
and operation supported. Use a graph showing the design of the
structures. Also show the flow of the main operations and how they
affect the structures. Some example message sequence chart is depicted.
Below. You may use psedu-code or capture parts of your code with good
comments. Be creative.

#box(image("./media/media/image3.png", height: 1.3759995625546806in, width: 2.558438320209974in))

Figure 1: Example Data Structure Design

#box(image("./media/media/image4.jpeg", height: 2.6720002187226597in, width: 2.1121062992125985in))

Figure 2: Flow chart for certain component

#box(image("./media/media/image5.jpeg", height: 2.3114523184601925in, width: 3.68in))

Figure 3: Message Sequence showing object interaction

= Results and Discussion
<results-and-discussion>
Table 1: CQI Index and Corresponding MCS

#figure(
  align(center)[#table(
    columns: (13.47%, 26.46%, 24.44%, 35.64%),
    align: (auto,auto,auto,auto,),
    table.header([CQI], [Modulation], [Effective Code Rate], [ECRx1024],),
    table.hline(),
    [0], table.cell(colspan: 3)[No transmission],
    [1], [4QAM], [0.0762], [78],
    [2], [4QAM], [0.1172], [120],
    [3], [4QAM], [0.1885], [193],
    [4], [4QAM], [0.3008], [308],
    [5], [4QAM], [0.4385], [449],
    [6], [4QAM], [0.5879], [602],
    [7], [16QAM], [0.3691], [378],
    [8], [16QAM], [0.4785], [490],
    [9], [16QAM], [0.6016], [616],
    [10], [64QAM], [0.4551], [466],
    [11], [64QAM], [0.5537], [567],
    [12], [64QAM], [0.6504], [666],
    [13], [64QAM], [0.7539], [772],
    [14], [64QAM], [0.8525], [873],
    [15], [64QAM], [0.9258], [948],
  )]
  , kind: table
  )

Figure Example below (format as Figure).

#box(image("./media/media/image6.png", height: 1.0in, width: 1.3373665791776028in))

Figure 4: Example Figure

= Any Other Relevant Information (change title to reflect what you want to add)
<any-other-relevant-information-change-title-to-reflect-what-you-want-to-add>
Anything else you need to add

= References
<references>
Format references as follows

#block[
#set enum(numbering: "1.", start: 1)
+ B. Rengarajan, A.L. Stolyar, and H. Viswanathan, \"Self-organizing
  Dynamic Fractional Frequency Reuse on the uplink of OFDMA systems\",
  ~in Proc. CISS, 2010, pp.1-6.

+ Harri Holma and Antti Toskala, \"LTE for UMTS: Evolution to
  LTE-Advanced\", John Wiley and Sons, 2011.
]

= Example for Usage of Template (Not to exist in your report, this is just a demo section)
<example-for-usage-of-template-not-to-exist-in-your-report-this-is-just-a-demo-section>
This section just shows you how to format your document and use the
template.

== Use of Pre-defined Styles in This Document
<use-of-pre-defined-styles-in-this-document>
When writing a document, pre-defined styles shall be used in order to
maintain consistency. This will automatically adjust font sizes, line
spaces and paragraphs spacing.

Use \"Normal\" style for all regular text.

Use styles \"Heading 1\", \"Heading 2\", \"Heading 3\", and \"Heading
4\" for the subsection of different levels. (More levels are discouraged
but if needed, one can then use Heading 5, Heading 6, etc).

== Tables and Figures
<tables-and-figures>
For tables use following as example of formatting. Table and figure
captions are formatted using the style \"Captions\". Table entries are
formatted with \"Table\" style.

== Code Snippets
<code-snippets>
Here are code snippets (format as ProgCode)

int main(int argc, char \*argv\[\])

{

int i, j, k;

function\_exit:

return (1);

}
