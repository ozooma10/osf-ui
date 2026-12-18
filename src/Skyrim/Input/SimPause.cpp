#include "Input/SimPause.h"

#include "Core/Log.h"
#include "RE/U/UI.h"

namespace OSFUI
{
	namespace
	{
		bool g_engaged{ false };
	}

	void SimPause::Apply(bool a_desired)
	{
		if (a_desired == g_engaged) return;

		auto* ui = RE::UI::GetSingleton();
		if (!ui) {
			static bool warned = false;
			if (a_desired && !warned) {
				warned = true;
				REX::WARN("SimPause: pause requested but RE::UI singleton is null; retrying");
			}
			return;
		}

		if (a_desired) {
			++ui->numPausesGame;
			REX::DEBUG("SimPause: engaged (UI::numPausesGame now {})", ui->numPausesGame);
		} else if (ui->numPausesGame > 0) {
			--ui->numPausesGame;
			REX::DEBUG("SimPause: released (UI::numPausesGame now {})", ui->numPausesGame);
		} else {
			REX::WARN("SimPause: UI::numPausesGame was already zero at release");
		}
		g_engaged = a_desired;
	}
}
