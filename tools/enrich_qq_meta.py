#!/usr/bin/env python3
"""把 QQ 音乐/Voyage catalog.json 的详细描述、标签、调音师 UIN 合并进模块 index.tsv。
保留前 4 列 (token/category/name/desc) 不变，追加 4 列：
  5 effectDetailDesc  6 effectTags("/"分隔)  7 authorUin  8 effectShortDesc
"""
import json, re, sys, os
root = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
cat = json.load(open(os.path.join(root, 'voyage/x/assets/supersound/catalog.json'), encoding='utf-8'))
idx_path = os.path.join(root, 'oxyfx/module/system/vendor/lib64/soundfx/qq/index.tsv')

def clean(s):
    return re.sub(r'\s+', ' ', str(s or '')).strip()

rec = {str(x['effectId']): x for x in cat.get('recommend', [])}
ugc = {str(x['effectId']): x for x in cat.get('ugc', [])}
out = []
matched = 0
for line in open(idx_path, encoding='utf-8'):
    line = line.rstrip('\n')
    if not line.strip():
        continue
    cols = line.split('\t')
    tok, kind, name = cols[0], cols[1], cols[2]
    desc = cols[3] if len(cols) > 3 else ''
    meta = rec.get(tok[1:]) if tok.startswith('r') else ugc.get(tok[1:])
    if meta:
        detail = clean(meta.get('effectDetailDesc'))
        tags = '/'.join(clean(t) for t in (meta.get('effectTags') or []) if clean(t))
        author = str(meta.get('authorUin') or '') if meta.get('authorUin') else ''
        short = clean(meta.get('effectShortDesc'))
        matched += 1
    else:
        detail = clean(desc)
        # 少数老官方音效不在 catalog 里，从原短描述里取分类
        tags = clean(desc).split(' ')[0] if desc else ''
        author = ''
        short = ''
    out.append('\t'.join([tok, kind, clean(name), clean(desc), detail, tags, author, short]))
open(idx_path, 'w', encoding='utf-8').write('\n'.join(out) + '\n')
print(f'enriched {len(out)} rows, matched catalog {matched}, unmatched {len(out)-matched}')
