# 0062 (C15 item 1, user 2026-11-24): a quick click (button down and up between two LVGL
# pointer reads, ~16-20 ms) was lost: MouseEventHandler overwrote PRESSED with RELEASED
# before PointerRead saw it. Latch the press: if the button goes up before the press was
# read, report PRESSED on the next read and RELEASED on the one after.
import sys
p = sys.argv[1]
s = open(p).read()

def sub(old, new, first=False):
    # first=True: the touch screen handler further down has the same line; change only
    # the mouse handler's (the first one).
    global s
    if s.count(old) != 1 and not (first and s.count(old) >= 1):
        sys.exit('lvgl.cpp: pattern not found: ' + old[:60])
    s = s.replace(old, new, 1)

sub('void CLVGL::PointerRead (lv_indev_t *pIndev, lv_indev_data_t *pData)',
    'static volatile bool s_xdosPressSeen = true;      // 0062 click latch\n'
    'static volatile bool s_xdosReleasePending = false;\n\n'
    'void CLVGL::PointerRead (lv_indev_t *pIndev, lv_indev_data_t *pData)')
sub('\t\t\ts_pThis->m_PointerData.state = LV_INDEV_STATE_PRESSED;\n',
    '\t\t\ts_pThis->m_PointerData.state = LV_INDEV_STATE_PRESSED;\n'
    '\t\t\ts_xdosPressSeen = false;\n'
    '\t\t\ts_xdosReleasePending = false;\n', True)
sub('\t\t\ts_pThis->m_PointerData.state = LV_INDEV_STATE_RELEASED;\n',
    '\t\t\tif (!s_xdosPressSeen)\n'
    '\t\t\t\ts_xdosReleasePending = true;   // press not read yet: release on the next read\n'
    '\t\t\telse\n'
    '\t\t\t\ts_pThis->m_PointerData.state = LV_INDEV_STATE_RELEASED;\n', True)
sub('\tpData->state = s_pThis->m_PointerData.state;\n',
    '\tif (s_xdosPressSeen && s_xdosReleasePending)\n'
    '\t{\n'
    '\t\ts_xdosReleasePending = false;\n'
    '\t\ts_pThis->m_PointerData.state = LV_INDEV_STATE_RELEASED;\n'
    '\t}\n'
    '\tpData->state = s_pThis->m_PointerData.state;\n'
    '\tif (pData->state == LV_INDEV_STATE_PRESSED)\n'
    '\t\ts_xdosPressSeen = true;\n')
open(p, 'w').write(s)
