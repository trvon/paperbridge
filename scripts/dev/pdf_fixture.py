"""Single-page synthetic PDF with a WinAnsi accented character."""

import base64

# river_pdf() encrypted by pypdf 7.4.2: RC4 with 128 bits, no password to open it.
ENCRYPTED_RIVER_PDF = base64.b64decode(
    "JVBERi0xLjMKJeLjz9MKMSAwIG9iago8PAovVHlwZSAvQ2F0YWxvZwovUGFnZXMgMiAwIFIKPj4K"
    "ZW5kb2JqCjIgMCBvYmoKPDwKL1R5cGUgL1BhZ2VzCi9LaWRzIFsgMyAwIFIgXQovQ291bnQgMQo+"
    "PgplbmRvYmoKMyAwIG9iago8PAovVHlwZSAvUGFnZQovUGFyZW50IDIgMCBSCi9NZWRpYUJveCBb"
    "IDAgMCA2MTIgNzkyIF0KL0NvbnRlbnRzIDQgMCBSCi9SZXNvdXJjZXMgPDwKL0ZvbnQgPDwKL0Yx"
    "IDUgMCBSCj4+Cj4+Cj4+CmVuZG9iago0IDAgb2JqCjw8Ci9MZW5ndGggNTQKPj4Kc3RyZWFtCvob"
    "cWRXDhTcy0tqVpqwNLN79H3ryZBzO6qPF0iR0AYMl3vy2qlYGPUAgbtgMex+YWC4ivcyHgplbmRz"
    "dHJlYW0KZW5kb2JqCjUgMCBvYmoKPDwKL1R5cGUgL0ZvbnQKL1N1YnR5cGUgL1R5cGUxCi9CYXNl"
    "Rm9udCAvSGVsdmV0aWNhCi9FbmNvZGluZyAvV2luQW5zaUVuY29kaW5nCj4+CmVuZG9iago2IDAg"
    "b2JqCjw8Ci9WIDIKL1IgMwovTGVuZ3RoIDEyOAovUCA0Mjk0OTY3MjkyCi9GaWx0ZXIgL1N0YW5k"
    "YXJkCi9PIDw1NjZmYTg3M2VlMzNjNzk3Y2QzYjkwNGZkYWRmODE0YWZhMzRkZjlhMzhmNmVkNDFi"
    "OTg0ZTJjNmRhMmFhNmY1PgovVSA8MGIwNDZkZjdmNWYxZjI1YTYyY2E0Mzk3NGNlZTBjMmEyOGJm"
    "NGU1ZTRlNzU4YTQxNjQwMDRlNTZmZmZhMDEwOD4KPj4KZW5kb2JqCnhyZWYKMCA3CjAwMDAwMDAw"
    "MDAgNjU1MzUgZiAKMDAwMDAwMDAxNSAwMDAwMCBuIAowMDAwMDAwMDY0IDAwMDAwIG4gCjAwMDAw"
    "MDAxMjMgMDAwMDAgbiAKMDAwMDAwMDI1MSAwMDAwMCBuIAowMDAwMDAwMzU1IDAwMDAwIG4gCjAw"
    "MDAwMDA0NTIgMDAwMDAgbiAKdHJhaWxlcgo8PAovU2l6ZSA3Ci9Sb290IDEgMCBSCi9JRCBbIDxi"
    "YjE2MTg3MmMyMThhZWU1MGMxNjkzNGIwNDgzNDA5Mz4gPGJiMTYxODcyYzIxOGFlZTUwYzE2OTM0"
    "YjA0ODM0MDkzPiBdCi9FbmNyeXB0IDYgMCBSCj4+CnN0YXJ0eHJlZgo2NjcKJSVFT0YK"
)


RIVER = b"BT /F1 12 Tf 72 720 Td (Caf\\351 river ecology.) Tj ET\n"


def river_pdf(text=RIVER, font=b"/Encoding /WinAnsiEncoding "):
    objects = [
        b"<< /Type /Catalog /Pages 2 0 R >>",
        b"<< /Type /Pages /Kids [3 0 R] /Count 1 >>",
        (
            b"<< /Type /Page /Parent 2 0 R /MediaBox [0 0 612 792] /Contents 5 0 R "
            b"/Resources << /Font << /F1 4 0 R >> >> >>"
        ),
        b"<< /Type /Font /Subtype /Type1 /BaseFont /Helvetica " + font + b">>",
        f"<< /Length {len(text)} >>\nstream\n".encode() + text + b"endstream",
    ]
    pdf = bytearray(b"%PDF-1.4\n")
    xref = bytearray(b"xref\n0 6\n0000000000 65535 f \n")
    for index, obj in enumerate(objects, 1):
        xref.extend(f"{len(pdf):010d} 00000 n \n".encode())
        pdf.extend(f"{index} 0 obj\n".encode() + obj + b"\nendobj\n")
    trailer = f"trailer\n<< /Root 1 0 R /Size 6 >>\nstartxref\n{len(pdf)}\n%%EOF\n"
    return bytes(pdf + xref + trailer.encode())
