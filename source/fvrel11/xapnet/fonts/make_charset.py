# Traditional Chinese charset for the XDOS LVGL font: Big5 level-1 (5401 常用字) +
# CJK / full-width punctuation. ASCII is added by the converter with --range.
chars=set()
for hi in range(0xA4,0xC7):
    for lo in list(range(0x40,0x7F))+list(range(0xA1,0xFF)):
        code=bytes([hi,lo])
        if (hi,lo)>(0xC6,0x7E): continue
        try: chars.add(code.decode('cp950'))
        except UnicodeDecodeError: pass
punct="、。，．：；？！「」『』（）《》〈〉【】〔〕…‥—–～·・‧﹏￥％＃＆＊＠　＋－＝／＼｜０１２３４５６７８９"
chars.update(punct)
chars.update(chr(c) for c in range(0xFF01,0xFF5F))
chars=sorted(c for c in chars if len(c)==1 and ord(c)>0x7E)
open('charset.txt','w',encoding='utf-8').write(''.join(chars))
print(len(chars))
