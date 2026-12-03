/*
 * This file is part of OpenTTD.
 * OpenTTD is free software; you can redistribute it and/or modify it under the terms of the GNU General Public License as published by the Free Software Foundation, version 2.
 * OpenTTD is distributed in the hope that it will be useful, but WITHOUT ANY WARRANTY; without even the implied warranty of MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.
 * See the GNU General Public License for more details. You should have received a copy of the GNU General Public License along with OpenTTD. If not, see <https://www.gnu.org/licenses/old-licenses/gpl-2.0>.
 */

/** @file test_server_game_speed.cpp Tests for how fast a network server runs the game. */

#include "../stdafx.h"

#include "../3rdparty/catch2/catch.hpp"

#include "../core/backup_type.hpp"
#include "../openttd.h"
#include "../video/video_driver.hpp"

#include "../safeguards.h"

extern bool _network_server;

/** A video driver that does nothing, so the game tick interval can be checked. */
class TestVideoDriver : public VideoDriver {
public:
	const char *Start(const StringList &) override { return nullptr; }
	void Stop() override {}
	const char *GetName() const override { return "test"; }
	void MakeDirty(int, int, int, int) override {}
	void MainLoop() override {}
	bool ChangeResolution(int, int) override { return false; }
	bool ToggleFullscreen(bool) override { return false; }

	using VideoDriver::GetGameInterval;
};

TEST_CASE("Server game speed only slows down a running network server")
{
	TestVideoDriver driver;
	AutoRestoreBackup game_speed(_game_speed, static_cast<uint16_t>(100));
	AutoRestoreBackup pause_mode(_pause_mode, PauseModes{});
	AutoRestoreBackup server_game_speed(_settings_client.network.server_game_speed, static_cast<uint8_t>(50));
	AutoRestoreBackup network_server(_network_server, true);

	/* At 50% the server waits twice as long between ticks. */
	CHECK(driver.GetGameInterval() == std::chrono::milliseconds(2 * MILLISECONDS_PER_TICK));

	/* Clients and single player games keep the normal speed. */
	_network_server = false;
	CHECK(driver.GetGameInterval() == std::chrono::milliseconds(MILLISECONDS_PER_TICK));

	/* A paused server keeps the normal pace, so joining clients are not slowed down. */
	_network_server = true;
	_pause_mode.Set(PauseMode::Normal);
	CHECK(driver.GetGameInterval() == std::chrono::milliseconds(MILLISECONDS_PER_TICK));
}
