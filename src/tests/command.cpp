/*
 * This file is part of OpenTTD.
 * OpenTTD is free software; you can redistribute it and/or modify it under the terms of the GNU General Public License as published by the Free Software Foundation, version 2.
 * OpenTTD is distributed in the hope that it will be useful, but WITHOUT ANY WARRANTY; without even the implied warranty of MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.
 * See the GNU General Public License for more details. You should have received a copy of the GNU General Public License along with OpenTTD. If not, see <https://www.gnu.org/licenses/old-licenses/gpl-2.0>.
 */

/** @file command.cpp Test command serialisation. */

#include "../stdafx.h"

#include "../3rdparty/catch2/catch.hpp"
#include "../core/backup_type.hpp"
#include "../core/serialisation.hpp"
#include "../core/format.hpp"
#include "../strings_func.h"

#include "../command_func.h"
#include "../company_base.h"
#include "../company_cmd.h"
#include "../company_func.h"
#include "../landscape_cmd.h"
#include "../misc_cmd.h"
#include "../newgrf_newsignals.h"
#include "../news_cmd.h"
#include "../plans_cmd.h"
#include "../rail_cmd.h"
#include "../rail_map.h"
#include "../scope.h"
#include "../settings_cmd.h"
#include "../settings_type.h"
#include "../signs_cmd.h"
#include "../tracerestrict_cmd.h"
#include "../tunnel_base.h"
#include "../tunnelbridge_map.h"
#include "../vehicle_cmd.h"

#include "../3rdparty/fmt/ranges.h"
#include "../3rdparty/fmt/std.h"

TEST_CASE("Dragging signal conversion preserves existing directions", "[command][signals]")
{
	AllocateMap(64, 64);
	Company *company = Company::CreateAtIndex(CompanyID(0));
	Backup<CompanyID> current_company(_current_company, company->index, FILE_LINE);
	Backup signal_styles(_enabled_new_signal_styles_mask, 1, FILE_LINE);
	Backup braking(_settings_game.vehicle.train_braking_model, TBM_ORIGINAL, FILE_LINE);
	UpdateRealisticBrakingTypeCache();
	auto cleanup = scope_guard([&] {
		UpdateSignalsInBuffer();
		_tunnel_pool.CleanPool();
		braking.Restore();
		UpdateRealisticBrakingTypeCache();
		signal_styles.Restore();
		current_company.Restore();
		_company_pool.CleanPool();
		DeallocateMap();
	});

	const TileIndex first = TileXY(10, 10);
	const TileIndex second = TileXY(11, 10);
	const TileIndex gap = TileXY(12, 10);
	const TileIndex two_sided = TileXY(13, 10);
	const TileIndex outside = TileXY(14, 10);
	const uint8_t forward = SignalAlongTrackdir(TRACKDIR_X_SW);
	const uint8_t backward = SignalAlongTrackdir(TRACKDIR_X_NE);

	for (TileIndex tile : {first, second, gap, two_sided, outside}) {
		MakeRailNormal(tile, company->index, TRACK_BIT_X, RailType{0});
	}
	auto put_signal = [&](TileIndex tile, SignalType type, uint8_t facing) {
		SetHasSignals(tile, true);
		SetPresentSignals(tile, facing);
		SetSignalType(tile, TRACK_X, type);
		company->infrastructure.signal += CountBits(facing);
	};
	put_signal(first, SignalType::Block, forward);
	put_signal(second, SignalType::Path, backward);
	put_signal(two_sided, SignalType::Block, SignalOnTrack(TRACK_X));
	put_signal(outside, SignalType::PathOneWay, forward);

	auto convert = [&](DoCommandFlags flags, TileIndex start, TileIndex end, SignalType type) {
		return Command<Commands::BuildSignalLong>::Do(flags, start, end, TRACK_X, type, SignalVariant::Electric,
				0, false, SignalDragFlags::Convert, 16);
	};
	REQUIRE(convert({}, two_sided, first, SignalType::PathOneWay).Succeeded());
	CHECK(GetSignalType(first, TRACK_X) == SignalType::Block);
	REQUIRE(convert(DoCommandFlag::Execute, two_sided, first, SignalType::PathOneWay).Succeeded());

	CHECK(GetSignalType(first, TRACK_X) == SignalType::PathOneWay);
	CHECK(GetPresentSignals(first) == forward);
	CHECK(GetSignalType(second, TRACK_X) == SignalType::PathOneWay);
	CHECK(GetPresentSignals(second) == backward);
	CHECK_FALSE(HasSignalOnTrack(gap, TRACK_X));
	CHECK(GetSignalType(two_sided, TRACK_X) == SignalType::PathOneWay);
	CHECK(GetPresentSignals(two_sided) == backward);
	CHECK(GetSignalType(outside, TRACK_X) == SignalType::PathOneWay);
	CHECK(company->infrastructure.signal == 4);

	for (SignalType type : {SignalType::Block, SignalType::Path}) {
		REQUIRE(convert(DoCommandFlag::Execute, first, two_sided, type).Succeeded());
		CHECK(GetSignalType(first, TRACK_X) == type);
		CHECK(GetSignalType(second, TRACK_X) == type);
		CHECK(GetSignalType(two_sided, TRACK_X) == type);
		CHECK(GetPresentSignals(first) == forward);
		CHECK(GetPresentSignals(second) == backward);
		CHECK(GetPresentSignals(two_sided) == backward);
	}
	CHECK(GetSignalType(outside, TRACK_X) == SignalType::PathOneWay);
	CHECK(GetPresentSignals(outside) == forward);

	const TileIndex north_portal = TileXY(20, 20);
	const TileIndex south_portal = TileXY(25, 20);
	const Tunnel *tunnel = Tunnel::Create(north_portal, south_portal, 0, false);
	MakeRailTunnel(north_portal, company->index, tunnel->index, DiagDirection::SW, RailType{0});
	MakeRailTunnel(south_portal, company->index, tunnel->index, DiagDirection::NE, RailType{0});
	REQUIRE(Command<Commands::BuildSignal>::Do(DoCommandFlag::Execute, south_portal, TRACK_X, SignalType::Block, SignalVariant::Electric,
			0, 2, BuildSignalFlags::None, SCG_CURRENT_GROUP, 0, 0).Succeeded());
	const uint signal_count = company->infrastructure.signal;
	REQUIRE(convert(DoCommandFlag::Execute, north_portal, south_portal, SignalType::PathOneWay).Succeeded());
	CHECK(IsTunnelBridgeSignalSimulationEntrance(south_portal));
	CHECK(IsTunnelBridgeSignalSimulationExit(north_portal));
	CHECK(IsTunnelBridgePBS(north_portal));
	CHECK(IsTunnelBridgePBS(south_portal));
	CHECK(company->infrastructure.signal == signal_count);
}

template <Commands Cmd, typename F, typename E = std::monostate>
bool TestGeneralCommandPayload(const CmdPayload<Cmd> &src_payload, F payload_checker, E payload_equality = {})
{
	static constexpr TileIndex TEST_TILE{0x12345678};
	static constexpr StringID TEST_ERROR{0xcafe};

	using PayloadType = CmdPayload<Cmd>;
	const DynBaseCommandContainer src_cmd(Cmd, TEST_ERROR, TEST_TILE, src_payload.Clone());

	std::vector<uint8_t> data;
	BufferSerialisationRef buffer(data);
	src_cmd.Serialise(buffer);
	CHECK(data.size() >= 10); // Commands, error message, tile, payload size

	const uint16_t payload_size = data[8] + (data[9] << 8);
	CHECK(data.size() == payload_size + 10u);

	std::span<const uint8_t> payload_data(data.begin() + 10, data.end());
	if (!payload_checker(payload_data)) return false;

	DeserialisationBuffer deserialise(data.data(), data.size());
	DynBaseCommandContainer recv_cmd{};
	const char *err = recv_cmd.Deserialise(deserialise);
	if (err != nullptr) {
		WARN(fmt::format("DynBaseCommandContainer.Deserialise: error: {}", err));
		return false;
	}
	bool bytes_left = deserialise.CanRecvBytes(1, false);
	if (deserialise.error || bytes_left) {
		WARN(fmt::format("Deserialise: error: {}, bytes left: {}", deserialise.error, bytes_left));
		return false;
	}

	CHECK(recv_cmd.cmd == src_cmd.cmd);
	CHECK(recv_cmd.error_msg == src_cmd.error_msg);
	CHECK(recv_cmd.tile == src_cmd.tile);
	CHECK(recv_cmd.payload != nullptr);
	CHECK(recv_cmd.payload->IsType<PayloadType>());

	const PayloadType *recv_payload = recv_cmd.payload->AsType<CmdPayload<Cmd>>();

	if constexpr (std::is_same_v<E, std::monostate>) {
		CHECK(*recv_payload == src_payload);
	} else {
		CHECK(payload_equality(*recv_payload, src_payload));
	}

	return true;
}

struct PayloadChecker {
	std::initializer_list<uint8_t> expected;

	bool operator()(std::span<const uint8_t> payload_data) const
	{
		if (payload_data.size() != expected.size() || !std::equal(payload_data.begin(), payload_data.end(), expected.begin(), expected.end())) {
			WARN(fmt::format("Serialise: {:X} != {:X}", fmt::join(payload_data, ", "), fmt::join(expected, ", ")));
			return false;
		}
		return true;
	}
};

template <Commands Cmd>
bool TestCommandPayload(const typename CmdPayload<Cmd>::Tuple &values, std::initializer_list<uint8_t> expected)
{
	return TestGeneralCommandPayload<Cmd>(std::apply(CmdPayload<Cmd>::Make, values), PayloadChecker{expected});
}

TEST_CASE("CmdDataT simple tests")
{
	CHECK(CmdPayload<Commands::RemovePlan>::Make(PlanID{5}) == CmdPayload<Commands::RemovePlan>::Make(PlanID{5}));
	CHECK(CmdPayload<Commands::RemovePlan>::Make(PlanID{5}) != CmdPayload<Commands::RemovePlan>::Make(PlanID{6}));

	CHECK(TestCommandPayload<Commands::AddPlan>({}, {}));
	CHECK(TestCommandPayload<Commands::RemovePlan>({ PlanID{5} }, { 5, 0 }));
	CHECK(TestCommandPayload<Commands::RenamePlan>({ PlanID{6}, "abc" }, { 6, 0, 0x61, 0x62, 0x63, 0 }));
	CHECK(TestCommandPayload<Commands::RenamePlan>({ PlanID{6}, "abcdefabcdefabcdefabcdefabcdef" }, { 6, 0, 0x61, 0x62, 0x63, 0x64, 0x65, 0x66, 0x61, 0x62, 0x63, 0x64, 0x65, 0x66, 0x61, 0x62, 0x63, 0x64, 0x65, 0x66, 0x61, 0x62, 0x63, 0x64, 0x65, 0x66, 0x61, 0x62, 0x63, 0x64, 0x65, 0x66, 0 }));
	CHECK(TestCommandPayload<Commands::ChangePlanVisibility>({ PlanID{7}, true }, { 7, 0, 1 }));
	CHECK(TestCommandPayload<Commands::StartStopVehicle>({ VehicleID{8}, true }, { 8, 1 }));
	CHECK(TestCommandPayload<Commands::MoneyCheat>({ 0 }, { 0 }));
	CHECK(TestCommandPayload<Commands::MoneyCheat>({ -1 }, { 1 }));
	CHECK(TestCommandPayload<Commands::MoneyCheat>({ 1 }, { 2 }));
	CHECK(TestCommandPayload<Commands::MoneyCheat>({ 1000000 }, { 0xDE, 0x84, 0x80 }));
}

TEST_CASE("TupleRefCmdData tests")
{
	CmdCompanyCtrlData payload = CmdCompanyCtrlData::Make(CompanyCtrlAction::NewAI, CompanyID{2}, CompanyRemoveReason{3}, {}, CompanyID{5});
	CHECK(TestGeneralCommandPayload<Commands::CompanyControl>(payload, PayloadChecker{{ 1, 2, 3, 0, 5 }}));

	CmdCompanyCtrlData payload2 = payload;
	SetPreCheckedCommandPayloadClientID(Commands::CompanyControl, payload2, ClientID{4});
	CHECK(payload2 != payload);
	CHECK(TestGeneralCommandPayload<Commands::CompanyControl>(payload2, PayloadChecker{{ 1, 2, 3, 4, 5 }}));
}

TEST_CASE("RGB company colour command network serialisation", "[company240][rgb]")
{
	for (uint32_t rgb : {0u, 0x123ABCu, 0xFFFFFFu, UINT32_MAX}) {
		for (bool primary : {false, true}) {
			auto payload = CmdPayload<Commands::SetCompanyRGBColour>::Make(primary, rgb);
			CHECK(TestGeneralCommandPayload<Commands::SetCompanyRGBColour>(payload, [](std::span<const uint8_t> data) { return !data.empty(); }));
		}
	}
}

TEST_CASE("Command string sanitise tests")
{
	auto non_string = CmdPayload<Commands::AddPlan>::Make();
	CHECK(non_string.GetOperations().sanitise_strings == nullptr);

	auto simple_string = CmdPayload<Commands::RenameSign>::Make(SignID{1}, "ab_\x1F\x1E_cd", Colours::Invalid);
	simple_string.SanitiseStrings(StringValidationSetting::ReplaceWithQuestionMark);
	CHECK(simple_string.GetValue<1>() == "ab_??_cd");
	CHECK(simple_string == CmdPayload<Commands::RenameSign>::Make(SignID{1}, "ab_??_cd", Colours::Invalid));
}

TEST_CASE("Command format debug summary")
{
	AllocateMap(64, 64);

	format_buffer buf;
	auto get_summary = [&buf](const CommandPayloadBase &payload) -> std::string_view {
		buf.clear();
		buf.format("{}", payload);
		return buf;
	};

	CHECK(get_summary(CmdPayload<Commands::AddPlan>::Make()) == "");
	CHECK(get_summary(CmdPayload<Commands::RenamePlan>::Make(PlanID{1}, "abc")) == "1");
	CHECK(get_summary(CmdPayload<Commands::StartStopVehicle>::Make(VehicleID{2}, true)) == "2, true");
	CHECK(get_summary(CmdPayload<Commands::ClearArea>::Make(TileIndex{0x405}, false)) == "405 (5 x 16), false");
	CHECK(get_summary(CmdPayload<Commands::ChangeSetting>::Make("setting_name", 1234)) == "setting_name, 1234");
	CHECK(get_summary(CmdPayload<Commands::ProgramTracerestrictSignal>::Make(TRACK_Y, TRDCT_MODIFY_ITEM, 5, 0x12345678, "string")) == "track: 1, type: 1 (modify), offset: 5, data: 12345678");
	CHECK(get_summary(CmdPayload<Commands::CreateCustomNewsItem>::Make(NewsType{1}, CompanyID{2}, VehicleID{42}, GetEncodedRawString("test string"))) == "1, 2, (2: 42)");
	CHECK(get_summary(CmdPayload<Commands::CreateCustomNewsItem>::Make(NewsType{1}, CompanyID{2}, IndustryID{42}, GetEncodedRawString("test string"))) == "1, 2, (4: 42)");

	TraceRestrictCreateSlotCmdData data;
	data.vehtype = VehicleType::Train;
	data.parent = TraceRestrictSlotGroupID{1};
	data.name = "slot name";
	data.max_occupancy = 2;
	CHECK(get_summary(data) == "vt: 0, parent: 1, max occupancy: 2");

	DeallocateMap();
}
