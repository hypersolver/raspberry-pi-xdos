# 0068 GPU screen rotation: LVGL works in the logical (rotated) size; the mouse reports
# physical framebuffer coordinates, which PointerRead turns into logical ones.
import sys
p = sys.argv[1]
s = open(p).read()

def sub(old, new):
    global s
    if s.count(old) != 1:
        sys.exit('lvgl.cpp: pattern not found: ' + old[:60])
    s = s.replace(old, new, 1)

sub('boolean CLVGL::Initialize (void)\n{',
    'extern "C" unsigned xdos_display_rotation;   // kernel.cpp: 0 / 90 / 180 / 270\n'
    'static unsigned s_xdosPhysWidth, s_xdosPhysHeight;\n'
    '// 0096 (user 2026-11-25 "KIOSK 轉角度的時候 滑鼠X Y 也要轉"): with a rotated screen the\n'
    '// mouse is set up on a logical-size display, so Circle adds the raw movement in the\n'
    '// rotated frame (mouse right = pointer right on the turned monitor). No status handler\n'
    '// is used, so XAPPs keep CMouseDevice::RegisterStatusHandler for themselves.\n'
    'class CXdosLogicalDisplay : public CDisplay\n'
    '{\n'
    'public:\n'
    '\tCXdosLogicalDisplay (void) : CDisplay (RGB565) {}\n'
    '\tunsigned m_nW = 0, m_nH = 0;\n'
    '\tunsigned GetWidth (void) const override { return m_nW; }\n'
    '\tunsigned GetHeight (void) const override { return m_nH; }\n'
    '\tunsigned GetDepth (void) const override { return 16; }\n'
    '\tvoid SetPixel (unsigned, unsigned, TRawColor) override {}\n'
    '\tvoid SetArea (const TArea &, const void *, TAreaCompletionRoutine *pRoutine = nullptr,\n'
    '\t\t      void *pParam = nullptr) override { if (pRoutine) (*pRoutine) (pParam); }\n'
    '};\n'
    'static CXdosLogicalDisplay s_xdosMouseSpace;\n\n'
    'boolean CLVGL::Initialize (void)\n{')
sub('\tsize_t nWidth = m_pDisplay->GetWidth ();\n\tsize_t nHeight = m_pDisplay->GetHeight ();\n',
    '\tsize_t nWidth = m_pDisplay->GetWidth ();\n\tsize_t nHeight = m_pDisplay->GetHeight ();\n'
    '\ts_xdosPhysWidth = nWidth;\n\ts_xdosPhysHeight = nHeight;\n'
    '\tif (xdos_display_rotation == 90 || xdos_display_rotation == 270)\n'
    '\t{\n\t\tconst size_t t = nWidth; nWidth = nHeight; nHeight = t;   // portrait\n\t}\n'
    '\ts_xdosMouseSpace.m_nW = nWidth;\n\ts_xdosMouseSpace.m_nH = nHeight;\n')
sub('\tpData->point.x = s_pThis->m_PointerData.point.x;\n\tpData->point.y = s_pThis->m_PointerData.point.y;\n',
    '\t{\n'
    '\t\tconst int px = s_pThis->m_PointerData.point.x, py = s_pThis->m_PointerData.point.y;\n'
    '\t\tconst int pw = (int) s_xdosPhysWidth, ph = (int) s_xdosPhysHeight;\n'
    '\t\t(void) pw; (void) ph;\n'
    '\t\tif (xdos_display_rotation && s_pThis->m_pMouseDevice)\n'
    '\t\t{\t// 0096: mouse moves in the rotated frame (Circle tracks it in s_xdosMouseSpace)\n'
    '\t\t\tpData->point.x = px; pData->point.y = py;\n'
    '\t\t}\n'
    '\t\telse switch (xdos_display_rotation)\n'
    '\t\t{\t// touch screen: absolute physical position, mapped\n'
    '\t\tcase 90:  pData->point.x = py;          pData->point.y = pw - 1 - px; break;\n'
    '\t\tcase 270: pData->point.x = ph - 1 - py; pData->point.y = px;          break;\n'
    '\t\tcase 180: pData->point.x = pw - 1 - px; pData->point.y = ph - 1 - py; break;\n'
    '\t\tdefault:  pData->point.x = px;          pData->point.y = py;          break;\n'
    '\t\t}\n'
    '\t}\n')
s = s.replace('Setup (m_pDisplay, FALSE)',
              'Setup (xdos_display_rotation ? (CDisplay *) &s_xdosMouseSpace : m_pDisplay, FALSE)')   # 0096
if s.count('&s_xdosMouseSpace : m_pDisplay') != 2:
    sys.exit('lvgl.cpp: mouse setup count changed')
open(p, 'w').write(s)
