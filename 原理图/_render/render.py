import pymupdf, os, json
src_dir = r"D:\DeskTop\Projects\新版烧录器\原理图"
out_dir = r"D:\DeskTop\Projects\新版烧录器\原理图\_render"
os.makedirs(out_dir, exist_ok=True)
files = [
    "烧录器主机.pdf",
    "烧录扩展板_TSOP48-56.pdf",
    "烧录扩展板_FX5U-CPU LFQFP176.pdf",
]
meta = []
for name in files:
    path = os.path.join(src_dir, name)
    doc = pymupdf.open(path)
    stem = name.replace(".pdf","").replace(" ","_")
    info = {"file": name, "pages": doc.page_count, "images": [], "texts": []}
    for i, page in enumerate(doc):
        # high-res render
        mat = pymupdf.Matrix(2.5, 2.5)
        pix = page.get_pixmap(matrix=mat, alpha=False)
        img_name = f"{stem}_p{i+1}.png"
        img_path = os.path.join(out_dir, img_name)
        pix.save(img_path)
        txt = page.get_text("text")
        txt_path = os.path.join(out_dir, f"{stem}_p{i+1}.txt")
        with open(txt_path, "w", encoding="utf-8") as f:
            f.write(txt)
        info["images"].append(img_path)
        info["texts"].append(txt_path)
        print(f"OK {name} page {i+1}/{doc.page_count} -> {img_name} {pix.width}x{pix.height} text_len={len(txt)}")
    meta.append(info)
    doc.close()
with open(os.path.join(out_dir, "meta.json"), "w", encoding="utf-8") as f:
    json.dump(meta, f, ensure_ascii=False, indent=2)
print("DONE")
