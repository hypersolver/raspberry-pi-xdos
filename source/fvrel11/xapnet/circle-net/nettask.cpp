//
// nettask.h
//
// Circle - A C++ bare metal environment for Raspberry Pi
// Copyright (C) 2015-2021  R. Stange <rsta2@o2online.de>
//
// This program is free software: you can redistribute it and/or modify
// it under the terms of the GNU General Public License as published by
// the Free Software Foundation, either version 3 of the License, or
// (at your option) any later version.
//
// This program is distributed in the hope that it will be useful,
// but WITHOUT ANY WARRANTY; without even the implied warranty of
// MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
// GNU General Public License for more details.
//
// You should have received a copy of the GNU General Public License
// along with this program.  If not, see <http://www.gnu.org/licenses/>.
//
#include <circle/net/nettask.h>
#include <circle/sched/scheduler.h>
#include <circle/sched/synchronizationevent.h>
#include <circle/timer.h>
#include <assert.h>

// XDOS adaptive network polling.
//
// Each Process() pass does a blocking LAN7800 bulk-in request (~130 us). With the USB SOF
// interrupt enabled, core 0 wakes 8000x/s, so a fixed 1 ms sleep really gives ~800-1000
// passes/s (~10 % of core 0) even when the network is idle. Poll every 1 ms only while
// frames moved recently, otherwise every XDOS_NET_IDLE_SLEEP_MS.
//   XDOS_NET_POLL_FIXED_MS     define (e.g. 1) to keep the old fixed interval (A/B baseline)
//   XDOS_NET_FAST_WINDOW_US    fast polling lasts this long after the last frame (20000)
//   XDOS_NET_IDLE_SLEEP_MS     interval while idle (10)
#ifndef XDOS_NET_FAST_WINDOW_US
#define XDOS_NET_FAST_WINDOW_US	20000U
#endif
#ifndef XDOS_NET_IDLE_SLEEP_MS
#define XDOS_NET_IDLE_SLEEP_MS	10U
#endif

extern "C"
{
	// Statistics for the XDOS [NET] report (written by the net task on core 0 only).
	volatile unsigned xdos_net_us;		// time spent in Process()
	volatile unsigned xdos_net_n;		// number of Process() passes
	volatile unsigned xdos_net_sleep_ms = 1;	// current polling interval
	extern volatile unsigned xdos_net_fetch_active;
	extern volatile unsigned xdos_net_frames;	// CNetDeviceLayer: frames sent + received
	int xdos_lan_wait (unsigned nMicroSeconds);	// 0131 lan7800 interrupt receive
	volatile unsigned xdos_wlan_rxq_n;	// 0138 frames queued by the Wi-Fi driver
	volatile int xdos_wlan_present;	// 0138 Wi-Fi is the net device in use
	extern volatile int xdos_wlan_evwait;	// 0138 A/B knob (kernel.cpp)
	void xdos_wlan_rx_notify (void);
}

// 0138: the Wi-Fi driver signals queued frames (patches/wlan_rx_event.py).
// Wi-Fi 收到封包的事件（喚醒網路程序）。
static CSynchronizationEvent s_XdosWlanEvent;

void xdos_wlan_rx_notify (void)
{
	s_XdosWlanEvent.Set ();
}

CNetTask::CNetTask (CNetSubSystem *pNetSubSystem)
:	m_pNetSubSystem (pNetSubSystem)
{
	SetName ("net");
}

CNetTask::~CNetTask (void)
{
	m_pNetSubSystem = 0;
}

void CNetTask::Run (void)
{
	unsigned nLastFrames = xdos_net_frames;
	unsigned nLastActive = CTimer::GetClockTicks ();

	while (1)
	{
		assert (m_pNetSubSystem != 0);
		const unsigned nStart = CTimer::GetClockTicks ();
		m_pNetSubSystem->Process ();
		const unsigned nEnd = CTimer::GetClockTicks ();
		xdos_net_us += nEnd - nStart;
		xdos_net_n++;

#ifdef XDOS_NET_POLL_FIXED_MS
		(void) nLastFrames;
		(void) nLastActive;
		xdos_net_sleep_ms = XDOS_NET_POLL_FIXED_MS;
#else
		if (xdos_net_frames != nLastFrames)
		{
			nLastFrames = xdos_net_frames;
			nLastActive = nEnd;
		}
		xdos_net_sleep_ms = (xdos_net_fetch_active || nEnd - nLastActive < XDOS_NET_FAST_WINDOW_US) ? 1U : XDOS_NET_IDLE_SLEEP_MS;
#endif

#ifndef XDOS_NET_BUSY_POLL
#define XDOS_NET_BUSY_POLL 1
#endif
		// 0128: while frames are flowing, only yield. MsSleep (1) came back every ~8 ms,
		// and the LAN7800 RX FIFO (12 KB, ~8 frames) overflowed in between, capping wired
		// downloads near 1.2 MB/s. Idle: sleep as before so Circle can enter WFI.
		// 0128：有封包時只讓出 CPU 不睡；閒置時照舊睡眠。
		// 0131: wired LAN receives by USB interrupt: block until frames arrive (or 1 ms /
		// the idle interval passes for TCP timers and outgoing data). / 有線網路等中斷事件。
		if (xdos_lan_wait (xdos_net_sleep_ms == 1U ? 1000U : XDOS_NET_IDLE_SLEEP_MS * 1000U))
		{
			continue;
		}
		// 0138: Wi-Fi receive is interrupt driven since 0137: block until the driver queues
		// a frame (or 1 ms / the idle interval passes for TCP timers and outgoing data).
		// Wi-Fi 也改成等事件：沒有封包就睡，收到才醒。
		if (xdos_wlan_present && xdos_wlan_evwait)
		{
			s_XdosWlanEvent.Clear ();
			if (xdos_wlan_rxq_n == 0)
			{
				s_XdosWlanEvent.WaitWithTimeout (xdos_net_sleep_ms == 1U ? 1000U : XDOS_NET_IDLE_SLEEP_MS * 1000U);
			}
			continue;
		}
		if (XDOS_NET_BUSY_POLL && xdos_net_sleep_ms == 1U)
		{
			CScheduler::Get ()->Yield ();
			continue;
		}
		// This polling task must become non-runnable between passes so
		// Circle can enter WFI when all other tasks are idle.
		CScheduler::Get ()->MsSleep (xdos_net_sleep_ms);
	}
}
