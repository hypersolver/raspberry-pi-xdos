// XDOS hardware PWM (analogWrite) for apps and sketches (R24, see xdos_pwm_api.h).
#include "xdos_pwm_api.h"
#include "xdos_corejobs.h"
#include <circle/pwmoutput.h>
#include <circle/gpiopin.h>
#include <circle/synchronize.h>

extern "C" int xdos_audio_jack_busy(void) __attribute__((weak));   // music host, if present

namespace {
constexpr unsigned kOsc = 19200000;
CPWMOutput *pwm;
unsigned freq = 490, range = 255;
struct Channel { unsigned pin = 0; int owner = -1; CGPIOPin gpio; };
Channel channels[2];                        // [0] = PWM_CHANNEL1, [1] = PWM_CHANNEL2

int ChannelOf(unsigned pin)
{
    return pin == 12 || pin == 18 ? 0 : pin == 13 || pin == 19 ? 1 : -1;
}

TGPIOMode AltOf(unsigned pin)              // 12/13: ALT0, 18/19: ALT5
{
    return pin < 18 ? GPIOModeAlternateFunction0 : GPIOModeAlternateFunction5;
}

void Restart()                              // core 0
{
    if (pwm) { pwm->Stop(); delete pwm; pwm = nullptr; }
    if (!channels[0].pin && !channels[1].pin) return;
    unsigned divider = kOsc / (freq * range);
    if (divider < 2) divider = 2;
    if (divider > 4095) divider = 4095;
    pwm = new CPWMOutput(GPIOClockSourceOscillator, divider, range, TRUE);
    if (pwm) pwm->Start();
}

struct Call { unsigned pin, a, b; int owner, result; };

void ConfigOnCore0(void *arg)
{
    Call &c = *static_cast<Call *>(arg);
    if (c.a < 1 || c.b < 2 || (u64)c.a * c.b > kOsc / 2) { c.result = -1; return; }
    freq = c.a;
    range = c.b;
    Restart();
    c.result = 0;
}

void AttachOnCore0(void *arg)
{
    Call &c = *static_cast<Call *>(arg);
    const int ch = ChannelOf(c.pin);
    c.result = -1;
    if (ch < 0) return;
    if (&xdos_audio_jack_busy && xdos_audio_jack_busy()) { c.result = -2; return; }
    Channel &k = channels[ch];
    if (k.pin && k.pin != c.pin) return;    // channel used by the other pin
    const bool fresh = !k.pin;
    k.pin = c.pin;
    k.owner = c.owner;
    k.gpio.AssignPin(c.pin);
    k.gpio.SetMode(AltOf(c.pin), FALSE);
    if (fresh) Restart();
    if (pwm) pwm->Write(ch + 1, 0);
    c.result = 0;
}

void DetachOnCore0(void *arg)
{
    const unsigned pin = *static_cast<unsigned *>(arg);
    const int ch = ChannelOf(pin);
    if (ch < 0 || channels[ch].pin != pin) return;
    if (pwm) pwm->Write(ch + 1, 0);
    channels[ch].gpio.SetMode(GPIOModeInput, FALSE);
    channels[ch].pin = 0;
    channels[ch].owner = -1;
    Restart();
}
} // namespace

extern "C" void xdos_pwm_release_slot(int slot)   // core 0, slot released
{
    for (Channel &k : channels)
        if (k.pin && k.owner == slot) { unsigned pin = k.pin; DetachOnCore0(&pin); }
}

extern "C" int xdos_pwm_config(unsigned frequency_hz, unsigned range_)
{
    Call c{0, frequency_hz, range_, -1, -1};
    xdos_call_core0(ConfigOnCore0, &c);
    return c.result;
}

extern "C" int xdos_pwm_attach(unsigned pin)
{
    Call c{pin, 0, 0, xdos_v2_slot_of(__builtin_return_address(0)), -1};
    xdos_call_core0(AttachOnCore0, &c);
    return c.result;
}

extern "C" int xdos_pwm_write(unsigned pin, unsigned value)
{
    const int ch = ChannelOf(pin);
    if (ch < 0 || channels[ch].pin != pin || !pwm) return -1;
    pwm->Write(ch + 1, value > range ? range : value);
    return 0;
}

extern "C" void xdos_pwm_detach(unsigned pin)
{
    xdos_call_core0(DetachOnCore0, &pin);
}
