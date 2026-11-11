from __future__ import annotations

from pathlib import Path

from PIL import Image, ImageDraw, ImageFont
from docx import Document
from docx.enum.section import WD_SECTION
from docx.enum.table import WD_ALIGN_VERTICAL, WD_CELL_VERTICAL_ALIGNMENT
from docx.enum.text import WD_ALIGN_PARAGRAPH
from docx.oxml import OxmlElement
from docx.oxml.ns import qn
from docx.shared import Inches, Pt, RGBColor


ROOT = Path(__file__).resolve().parents[1]
OUTPUT = ROOT / "docs" / "CS4390_Midterm_Progress_Report.docx"
EVIDENCE = ROOT / "docs" / "evidence"
COMPOSITE = EVIDENCE / "code_evidence_composite.jpg"


def set_cell_shading(cell, color: str) -> None:
    properties = cell._tc.get_or_add_tcPr()
    shading = properties.find(qn("w:shd"))
    if shading is None:
        shading = OxmlElement("w:shd")
        properties.append(shading)
    shading.set(qn("w:fill"), color)


def set_cell_margins(cell, top=65, start=75, bottom=65, end=75) -> None:
    properties = cell._tc.get_or_add_tcPr()
    margins = properties.first_child_found_in("w:tcMar")
    if margins is None:
        margins = OxmlElement("w:tcMar")
        properties.append(margins)
    for name, value in (("top", top), ("start", start), ("bottom", bottom), ("end", end)):
        node = margins.find(qn(f"w:{name}"))
        if node is None:
            node = OxmlElement(f"w:{name}")
            margins.append(node)
        node.set(qn("w:w"), str(value))
        node.set(qn("w:type"), "dxa")


def set_table_borders(table, color="D9D9D9", size="4") -> None:
    properties = table._tbl.tblPr
    borders = properties.first_child_found_in("w:tblBorders")
    if borders is None:
        borders = OxmlElement("w:tblBorders")
        properties.append(borders)
    for edge in ("top", "left", "bottom", "right", "insideH", "insideV"):
        element = borders.find(qn(f"w:{edge}"))
        if element is None:
            element = OxmlElement(f"w:{edge}")
            borders.append(element)
        element.set(qn("w:val"), "single")
        element.set(qn("w:sz"), size)
        element.set(qn("w:space"), "0")
        element.set(qn("w:color"), color)


def set_cell_width(cell, inches: float) -> None:
    cell.width = Inches(inches)
    properties = cell._tc.get_or_add_tcPr()
    width = properties.find(qn("w:tcW"))
    if width is None:
        width = OxmlElement("w:tcW")
        properties.append(width)
    width.set(qn("w:w"), str(int(inches * 1440)))
    width.set(qn("w:type"), "dxa")


def format_table(table, widths: list[float], font_size: float = 7.6) -> None:
    table.autofit = False
    table.alignment = WD_ALIGN_PARAGRAPH.CENTER
    set_table_borders(table)
    for row_index, row in enumerate(table.rows):
        for column_index, cell in enumerate(row.cells):
            set_cell_width(cell, widths[column_index])
            set_cell_margins(cell)
            cell.vertical_alignment = WD_CELL_VERTICAL_ALIGNMENT.CENTER
            if row_index == 0:
                set_cell_shading(cell, "1F4E78")
            elif row_index % 2 == 0:
                set_cell_shading(cell, "EAF2F8")
            for paragraph in cell.paragraphs:
                paragraph.paragraph_format.space_before = Pt(0)
                paragraph.paragraph_format.space_after = Pt(0)
                paragraph.paragraph_format.line_spacing = 1.0
                for run in paragraph.runs:
                    run.font.name = "Aptos"
                    run.font.size = Pt(font_size)
                    if row_index == 0:
                        run.font.bold = True
                        run.font.color.rgb = RGBColor(255, 255, 255)


def add_table(doc, headers: list[str], rows: list[list[str]], widths: list[float], font_size=7.6):
    table = doc.add_table(rows=1, cols=len(headers))
    table.rows[0]._tr.get_or_add_trPr().append(OxmlElement("w:tblHeader"))
    for index, header in enumerate(headers):
        table.cell(0, index).text = header
    for values in rows:
        cells = table.add_row().cells
        for index, value in enumerate(values):
            cells[index].text = value
    format_table(table, widths, font_size)
    return table


def add_heading(doc, text: str, level=1):
    paragraph = doc.add_paragraph(style=f"Heading {level}")
    paragraph.add_run(text)
    return paragraph


def add_caption(doc, text: str):
    paragraph = doc.add_paragraph(style="Caption")
    paragraph.alignment = WD_ALIGN_PARAGRAPH.LEFT
    paragraph.paragraph_format.keep_with_next = True
    paragraph.paragraph_format.space_before = Pt(2)
    paragraph.paragraph_format.space_after = Pt(4)
    run = paragraph.add_run(text)
    run.font.name = "Aptos"
    run.font.size = Pt(7.5)
    run.font.italic = True
    run.font.color.rgb = RGBColor(70, 70, 70)
    return paragraph


def set_picture_alt_text(run, title: str, description: str) -> None:
    drawing = run._r.find(qn("w:drawing"))
    if drawing is None:
        return
    doc_properties = drawing.find(".//" + qn("wp:docPr"))
    if doc_properties is not None:
        doc_properties.set("title", title)
        doc_properties.set("descr", description)


def make_code_composite() -> None:
    first = Image.open(EVIDENCE / "upload_server_code.jpg").convert("RGB")
    second = Image.open(EVIDENCE / "pthread_worker_code.jpg").convert("RGB")
    first = first.crop((70, 90, 1340, 870))
    second = second.crop((70, 90, 1340, 870))
    panel_width = 1260
    panel_height = 780
    first.thumbnail((panel_width, panel_height), Image.Resampling.LANCZOS)
    second.thumbnail((panel_width, panel_height), Image.Resampling.LANCZOS)
    label_height = 58
    canvas = Image.new("RGB", (panel_width * 2 + 20, panel_height + label_height), "white")
    canvas.paste(first, ((panel_width - first.width) // 2, label_height))
    canvas.paste(second, (panel_width + 20 + (panel_width - second.width) // 2, label_height))
    draw = ImageDraw.Draw(canvas)
    try:
        font = ImageFont.truetype("C:/Windows/Fonts/arialbd.ttf", 28)
    except OSError:
        font = ImageFont.load_default()
    draw.rectangle((0, 0, panel_width, label_height), fill="#1F4E78")
    draw.rectangle((panel_width + 20, 0, panel_width * 2 + 20, label_height), fill="#1F4E78")
    draw.text((20, 13), "Upload path and range validation", fill="white", font=font)
    draw.text((panel_width + 40, 13), "Bounded pthread worker creation", fill="white", font=font)
    canvas.save(COMPOSITE, quality=92)


def add_page_number(paragraph) -> None:
    paragraph.alignment = WD_ALIGN_PARAGRAPH.RIGHT
    run = paragraph.add_run("Page ")
    begin = OxmlElement("w:fldChar")
    begin.set(qn("w:fldCharType"), "begin")
    instruction = OxmlElement("w:instrText")
    instruction.set(qn("xml:space"), "preserve")
    instruction.text = " PAGE "
    end = OxmlElement("w:fldChar")
    end.set(qn("w:fldCharType"), "end")
    run._r.append(begin)
    run._r.append(instruction)
    run._r.append(end)
    run.font.size = Pt(8)
    run.font.color.rgb = RGBColor(90, 90, 90)


def build() -> None:
    make_code_composite()
    doc = Document()
    section = doc.sections[0]
    section.top_margin = Inches(0.38)
    section.bottom_margin = Inches(0.36)
    section.left_margin = Inches(0.5)
    section.right_margin = Inches(0.5)

    normal = doc.styles["Normal"]
    normal.font.name = "Aptos"
    normal.font.size = Pt(9.2)
    normal.paragraph_format.space_after = Pt(3)
    normal.paragraph_format.line_spacing = 1.0

    title_style = doc.styles["Title"]
    title_style.font.name = "Aptos Display"
    title_style.font.size = Pt(18)
    title_style.font.bold = True
    title_style.font.color.rgb = RGBColor(0, 0, 0)
    title_style.paragraph_format.space_after = Pt(1)
    title_properties = title_style._element.get_or_add_pPr()
    title_border = title_properties.find(qn("w:pBdr"))
    if title_border is not None:
        title_properties.remove(title_border)

    for name, size in (("Heading 1", 11.5), ("Heading 2", 9.8)):
        style = doc.styles[name]
        style.font.name = "Aptos"
        style.font.size = Pt(size)
        style.font.bold = True
        style.font.color.rgb = RGBColor(0, 0, 0)
        style.paragraph_format.space_before = Pt(5)
        style.paragraph_format.space_after = Pt(2)
        style.paragraph_format.keep_with_next = True

    footer = section.footer.paragraphs[0]
    footer.text = "CS 4390 Group Project   Midterm checkpoint   "
    add_page_number(footer)

    title = doc.add_paragraph(style="Title")
    title.alignment = WD_ALIGN_PARAGRAPH.CENTER
    title.add_run("CS 4390 Peer to Peer Midterm Progress Report")
    subtitle = doc.add_paragraph()
    subtitle.alignment = WD_ALIGN_PARAGRAPH.CENTER
    subtitle.paragraph_format.space_after = Pt(4)
    run = subtitle.add_run("November 11 2026 checkpoint   Person 3 contribution")
    run.font.size = Pt(9)
    run.font.bold = True
    run.font.color.rgb = RGBColor(70, 70, 70)

    add_heading(doc, "Objective and architecture")
    objective = doc.add_paragraph()
    objective.add_run(
        "The project creates a multithreaded TCP tracker and peers that register and refresh file ranges, discover tracker entries, retrieve verified tracker metadata, and transfer files across two machines. "
        "Each peer uses tracker connections for discovery and metadata, then connects directly to another peer for chunk transfer; the tracker does not carry the shared file bytes."
    )

    add_heading(doc, "Work completed and evidence")
    status_rows = [
        ["TCP tracker accepts simultaneous connections", "P1", "NOT TESTED", "Team tracker absent from repository"],
        ["createtracker manual request and reply", "P2 P3", "VERIFIED MOCK", "Observed <createtracker succ>"],
        ["updatetracker manual request and reply", "P2 P3", "VERIFIED MOCK", "Observed filename succ reply"],
        ["REQ LIST manual response", "P2 P3", "VERIFIED MOCK", "One-item framed list observed"],
        ["GET track metadata MD5 and cache", "P2 P3", "VERIFIED MOCK", "Valid cached tampered rejected"],
        ["Upload serves concurrent chunks up to 1024 bytes", "P3", "VERIFIED LOCAL", "Four clients 1 and 1024 pass 1025 rejects"],
        ["Two-machine file transfer and full MD5", "P3 P4", "NOT TESTED", "Needs second host and Person 4 integration"],
        ["Build configs smoke test integration support", "P5", "PARTIAL", "Person 3 build and three configs pass WSL"],
    ]
    add_table(doc, ["Component or check", "Owner", "Status", "Evidence"], status_rows,
              [2.75, 0.65, 1.15, 2.95], font_size=7.25)

    add_heading(doc, "Team member roles")
    roles_rows = [
        ["Cavdar, Munir Akif", "Confirm", "No completed contribution is evidenced in the empty team repository"],
        ["K, Vladislav", "Confirm", "No completed contribution is evidenced in the empty team repository"],
        ["Maqsood, Humza", "Confirm", "Repository owner; implementation contribution must be confirmed"],
        ["Pannala, Harihar", "Person 3", "Peer CLI, tracker client, verified cache, threaded upload server, periodic seed updates"],
        ["TBD, Fifth member", "Confirm", "Full name, person number, and actual contribution were not supplied"],
    ]
    add_table(doc, ["Member in provisional surname order", "Person", "Actual contribution supported by current evidence"],
              roles_rows, [2.0, 0.75, 4.75], font_size=7.35)
    note = doc.add_paragraph()
    note.paragraph_format.space_before = Pt(2)
    note.paragraph_format.space_after = Pt(0)
    lead = note.add_run("Roster action before submission  ")
    lead.bold = True
    note.add_run("Confirm all five names and person numbers, replace the TBD row, then re-sort by surname.")

    doc.add_page_break()
    add_heading(doc, "Demo proof and current gaps")
    test_paragraph = doc.add_paragraph()
    test_paragraph.alignment = WD_ALIGN_PARAGRAPH.CENTER
    test_paragraph.paragraph_format.space_after = Pt(0)
    image_run = test_paragraph.add_run()
    image_run.add_picture(str(EVIDENCE / "test_evidence.jpg"), width=Inches(6.45))
    set_picture_alt_text(image_run, "Person 3 test evidence",
                         "Visual Studio Code view of the observed build, tracker command replies, cache MD5 result, and concurrent upload results.")
    add_caption(doc, "Figure 1  Real single-host evidence from November 10. The threaded mock tracker exercised all four tracker commands; four simultaneous upload requests passed. This is not team-tracker or two-machine proof.")

    code_paragraph = doc.add_paragraph()
    code_paragraph.alignment = WD_ALIGN_PARAGRAPH.CENTER
    code_paragraph.paragraph_format.space_after = Pt(0)
    image_run = code_paragraph.add_run()
    image_run.add_picture(str(COMPOSITE), width=Inches(6.45))
    set_picture_alt_text(image_run, "Upload validation and pthread implementation",
                         "Two cropped code views showing safe upload validation and bounded pthread worker creation and detach.")
    add_caption(doc, "Figure 2  Real source views. The upload path enforces a safe basename, valid exclusive range, and 1,024-byte limit; the accept loop bounds workers before pthread_create and pthread_detach.")

    add_heading(doc, "Demo procedure and outcomes")
    outcomes = [
        ["A  Start team tracker and seed on Machine A; show two tracker clients", "BLOCKED", "No team tracker code or server log exists"],
        ["B  Run createtracker and updatetracker manually", "PARTIAL", "PASS against mock; team tracker not tested"],
        ["C  Run REQ LIST and GET sample.bin.track on Machine B", "PARTIAL", "PASS against mock; verified cache created"],
        ["D  Fetch the file across two machines and compare md5sum", "NOT TESTED", "Requires Person 4 client and reachable second host"],
        ["E  Show simultaneous peer chunk requests", "PASS LOCAL", "Four concurrent loopback clients served"],
    ]
    add_table(doc, ["Procedure", "Outcome", "Exact observation"], outcomes,
              [3.55, 0.9, 3.05], font_size=6.85)

    add_heading(doc, "Limitations and next steps")
    limitations = doc.add_paragraph()
    limitations.paragraph_format.space_after = Pt(1)
    limitations.add_run(
        "Automatic multipath download, assembled-file MD5, persisted resume ranges, restart recovery, and the final 13-peer timed run are unfinished. "
        "The proposed peer GET framing still needs Person 4 approval, and real networking may be blocked by firewall or IP configuration. "
        "Next, P4 should add parallel retrieval and full-file verification; P5 should persist verified ranges; P1 and P2 should integrate tracker handlers."
    )
    final_check = doc.add_paragraph()
    final_check.paragraph_format.space_before = Pt(1)
    final_check.paragraph_format.space_after = Pt(0)
    lead = final_check.add_run("Before Canvas submission  ")
    lead.bold = True
    final_check.add_run(
        "complete the roster, replace missing proof with real tracker and two-machine screenshots, record both hashes, rerun the four manual commands, and submit once by Wednesday November 11. CS 5390 teams must also arrange the TA lab demo."
    )

    OUTPUT.parent.mkdir(parents=True, exist_ok=True)
    doc.save(OUTPUT)
    print(OUTPUT)


if __name__ == "__main__":
    build()
