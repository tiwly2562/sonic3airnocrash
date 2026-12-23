/*
*	Part of the Oxygen Engine / Sonic 3 A.I.R. software distribution.
*	Copyright (C) 2017-2026 by Eukaryot
*
*	Published under the GNU GPLv3 open source software license, see license.txt
*	or https://www.gnu.org/licenses/gpl-3.0.en.html
*/

#include "oxygen/pch.h"
#include "oxygen/menu/devmode/windows/DebugToolsWindow.h"

#if defined(SUPPORT_IMGUI)

#include "oxygen/application/Application.h"
#include "oxygen/application/video/VideoOut.h"
#include "oxygen/menu/imgui/ImGuiHelpers.h"
#include "oxygen/rendering/parts/RenderParts.h"
#include "oxygen/simulation/EmulatorInterface.h"
#include "oxygen/simulation/Simulation.h"


namespace
{
	const char* SIZE_NAMES = "8 bit\0" "16 bit\0" "32 bit\0";

	// Invalid addresses make the emulator throw, so only let RAM, shared memory and (read-only) ROM through
	constexpr bool isValidRange(uint32 address, uint32 size, bool forWrite)
	{
		address &= 0x00ffffff;
		if (address >= 0xff0000)
			return (address - 0xff0000) + size <= 0x10000;
		if (address >= 0x800000 && address < 0x900000)
			return (address - 0x800000) + size <= 0x100000;
		return !forWrite && address < 0x400000 && address + size <= 0x400000;
	}
	static_assert(isValidRange(0xfffffe, 2, true));
	static_assert(isValidRange(0xfffffe00, 4, true));
	static_assert(!isValidRange(0xffffff, 2, true));
	static_assert(isValidRange(0x8fffff, 1, true));
	static_assert(!isValidRange(0x000100, 1, true));
	static_assert(isValidRange(0x000100, 1, false));
	static_assert(!isValidRange(0x500000, 1, false));

	uint32 readValue(EmulatorInterface& emulator, uint32 address, int size)
	{
		return (size == 1) ? emulator.readMemory8(address) : (size == 2) ? emulator.readMemory16(address) : emulator.readMemory32(address);
	}

	void writeValue(EmulatorInterface& emulator, uint32 address, int size, uint32 value)
	{
		if (size == 1)
			emulator.writeMemory8(address, (uint8)value);
		else if (size == 2)
			emulator.writeMemory16(address, (uint16)value);
		else
			emulator.writeMemory32(address, value);
	}

	bool inputHex(const char* label, uint32& value)
	{
		return ImGui::InputScalar(label, ImGuiDataType_U32, &value, nullptr, nullptr, "%X", ImGuiInputTextFlags_CharsHexadecimal);
	}

	// rand() only gives 15 bits on Windows
	uint32 random32()
	{
		return ((uint32)rand() << 16) ^ (uint32)rand();
	}

	std::wstring getStateFilename(int slot)
	{
		return Configuration::instance().mSaveStatesDirLocal + L"debugslot" + std::to_wstring(slot) + L".state";
	}
}


DebugToolsWindow::DebugToolsWindow() :
	DevModeWindowBase("Debug Tools", Category::MISC, 0)
{
}

bool DebugToolsWindow::buildWindow()
{
	// Freezes get applied here (once per rendered frame), so they keep working while the window is closed
	if (mAcceptedRisk && !mFreezes.empty())
	{
		EmulatorInterface& emulator = Application::instance().getSimulation().getEmulatorInterface();
		for (const Freeze& freeze : mFreezes)
		{
			if (freeze.mActive)
				writeValue(emulator, freeze.mAddress, freeze.mSize, freeze.mValue);
		}
	}
	return DevModeWindowBase::buildWindow();
}

void DebugToolsWindow::buildContent()
{
	ImGui::SetWindowPos(ImVec2(350.0f, 50.0f), ImGuiCond_FirstUseEver);
	ImGui::SetWindowSize(ImVec2(500.0f, 450.0f), ImGuiCond_FirstUseEver);

	ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(1.0f, 0.4f, 0.4f, 1.0f));
	ImGui::TextWrapped("WARNING: These tools may crash the game, corrupt save data or cause broken behavior. Save your progress before using them.");
	ImGui::PopStyleColor();
	ImGui::Checkbox("I understand the risk (unlock the dangerous tools)", &mAcceptedRisk);
	if (!mStatus.empty())
		ImGui::TextUnformatted(mStatus.c_str());

	if (ImGui::CollapsingHeader("Runtime Info"))
		buildInfo();
	if (ImGui::CollapsingHeader("Dumps"))
		buildDumps();
	if (ImGui::CollapsingHeader("RAM Search"))
		buildRamSearch();

	ImGui::BeginDisabled(!mAcceptedRisk);
	if (ImGui::CollapsingHeader("Memory Peek / Poke / Freeze"))
		buildMemory();
	if (ImGui::CollapsingHeader("CPU Registers"))
		buildRegisters();
	if (ImGui::CollapsingHeader("Simulation & Quick States"))
		buildSimulationTools();
	if (ImGui::CollapsingHeader("Experiments (Chaos)"))
		buildChaos();
	ImGui::EndDisabled();
}

void DebugToolsWindow::buildInfo()
{
	Simulation& simulation = Application::instance().getSimulation();
	EmulatorInterface& emulator = simulation.getEmulatorInterface();

	ImGui::Text("Frame: %u", simulation.getFrameNumber());
	ImGui::Text("Speed: %.2fx at %.1f Hz", simulation.getSpeed(), simulation.getSimulationFrequency());
	ImGui::Text("UI framerate: %.1f FPS", ImGui::GetIO().Framerate);
	ImGui::Text("ROM size: %u bytes", emulator.getRomSize());
	ImGui::Text("Shared memory usage bits: %016llX", (unsigned long long)emulator.getSharedMemoryUsage());
}

void DebugToolsWindow::buildDumps()
{
	EmulatorInterface& emulator = Application::instance().getSimulation().getEmulatorInterface();
	const std::wstring directory = Configuration::instance().mGameAppDataPath;
	const auto dump = [&](const wchar_t* filename, const uint8* data, size_t size)
	{
		const bool success = FTX::FileSystem->saveFile(directory + filename, data, size);
		mStatus = (success ? "Saved " : "Failed to save ") + WString(filename).toStdString() + " (app data folder)";
	};

	if (ImGui::Button("Dump RAM"))
		dump(L"dump_ram.bin", emulator.getRam(), 0x10000);
	ImGui::SameLine();
	if (ImGui::Button("Dump VRAM"))
		dump(L"dump_vram.bin", emulator.getVRam(), 0x10000);
	ImGui::SameLine();
	if (ImGui::Button("Dump Shared Memory"))
		dump(L"dump_shared.bin", emulator.getSharedMemory(), 0x100000);

	// These engine functions always write to "dump.bmp" in the working directory
	RenderParts& renderParts = VideoOut::instance().getRenderParts();
	if (ImGui::Button("Patterns to dump.bmp"))
		renderParts.dumpPatternsContent();
	ImGui::SameLine();
	if (ImGui::Button("Plane B to dump.bmp"))
		renderParts.dumpPlaneContent(0);
	ImGui::SameLine();
	if (ImGui::Button("Plane A to dump.bmp"))
		renderParts.dumpPlaneContent(1);
}

void DebugToolsWindow::buildRamSearch()
{
	EmulatorInterface& emulator = Application::instance().getSimulation().getEmulatorInterface();

	if (ImGui::Combo("Size##search", &mSearchSizeIndex, SIZE_NAMES))
		mCandidates.clear();
	const int size = 1 << mSearchSizeIndex;
	ImGui::InputScalar("Value (decimal)", ImGuiDataType_U32, &mSearchValue);

	if (ImGui::Button("New Search (all RAM)"))
	{
		mCandidates.clear();
		const uint32 step = (size == 1) ? 1 : 2;
		for (uint32 offset = 0; offset + size <= 0x10000; offset += step)
			mCandidates.push_back({ offset, readValue(emulator, 0xff0000 + offset, size) });
	}

	enum class Filter { NONE, EQUAL, CHANGED, UNCHANGED, INCREASED, DECREASED };
	Filter filter = Filter::NONE;
	if (ImGui::Button("== Value"))	 filter = Filter::EQUAL;
	ImGui::SameLine();
	if (ImGui::Button("Changed"))	 filter = Filter::CHANGED;
	ImGui::SameLine();
	if (ImGui::Button("Unchanged"))	 filter = Filter::UNCHANGED;
	ImGui::SameLine();
	if (ImGui::Button("Increased"))	 filter = Filter::INCREASED;
	ImGui::SameLine();
	if (ImGui::Button("Decreased"))	 filter = Filter::DECREASED;

	if (filter != Filter::NONE)
	{
		std::vector<Candidate> remaining;
		for (const Candidate& candidate : mCandidates)
		{
			const uint32 value = readValue(emulator, 0xff0000 + candidate.mOffset, size);
			const bool keep = (filter == Filter::EQUAL)		? (value == mSearchValue) :
							  (filter == Filter::CHANGED)	? (value != candidate.mLastValue) :
							  (filter == Filter::UNCHANGED)	? (value == candidate.mLastValue) :
							  (filter == Filter::INCREASED)	? (value > candidate.mLastValue) : (value < candidate.mLastValue);
			if (keep)
				remaining.push_back({ candidate.mOffset, value });
		}
		mCandidates.swap(remaining);
	}

	ImGui::Text("%d results (showing up to 50, click one to edit it below)", (int)mCandidates.size());
	for (size_t i = 0; i < std::min<size_t>(mCandidates.size(), 50); ++i)
	{
		const uint32 address = 0xff0000 + mCandidates[i].mOffset;
		if (ImGui::Selectable(*String(0, "%06X = %u", address, readValue(emulator, address, size))))
		{
			mAddress = address;
			mSizeIndex = mSearchSizeIndex;
		}
	}
}

void DebugToolsWindow::buildMemory()
{
	EmulatorInterface& emulator = Application::instance().getSimulation().getEmulatorInterface();

	inputHex("Address (hex)", mAddress);
	inputHex("Value (hex)", mValue);
	ImGui::Combo("Size##poke", &mSizeIndex, SIZE_NAMES);
	const int size = 1 << mSizeIndex;

	const bool canRead = isValidRange(mAddress, size, false);
	const bool canWrite = isValidRange(mAddress, size, true);
	if (canRead)
		ImGui::Text("Current: %X", readValue(emulator, mAddress, size));
	else
		ImGui::TextUnformatted("Invalid address (RAM FF0000, shared 800000, ROM below 400000)");

	ImGui::BeginDisabled(!canWrite);
	if (ImGui::Button("Write"))
		writeValue(emulator, mAddress, size, mValue);
	ImGui::SameLine();
	if (ImGui::Button("Freeze at Value") && mFreezes.size() < 32)
		mFreezes.push_back({ mAddress, mValue, size, true });
	ImGui::EndDisabled();

	for (size_t i = 0; i < mFreezes.size(); ++i)
	{
		ImGui::PushID((int)i);
		ImGui::Checkbox(*String(0, "%06X = %X (%d bit)", mFreezes[i].mAddress, mFreezes[i].mValue, mFreezes[i].mSize * 8), &mFreezes[i].mActive);
		ImGui::SameLine();
		const bool remove = ImGui::SmallButton("Remove");
		ImGui::PopID();
		if (remove)
		{
			mFreezes.erase(mFreezes.begin() + i);
			break;
		}
	}
}

void DebugToolsWindow::buildRegisters()
{
	EmulatorInterface& emulator = Application::instance().getSimulation().getEmulatorInterface();
	for (int i = 0; i < 16; ++i)
	{
		inputHex(*String(0, "%c%d", (i < 8) ? 'D' : 'A', i % 8), emulator.getRegister((size_t)i));
	}
}

void DebugToolsWindow::buildSimulationTools()
{
	Simulation& simulation = Application::instance().getSimulation();

	for (int slot = 1; slot <= 4; ++slot)
	{
		ImGui::PushID(slot);
		if (ImGui::Button("Save"))
		{
			simulation.saveState(getStateFilename(slot));
			mStatus = "Saved debug slot " + std::to_string(slot);
		}
		ImGui::SameLine();
		if (ImGui::Button("Load"))
		{
			// Check first, as "loadState" resets video and audio even when it fails
			const std::wstring filename = getStateFilename(slot);
			const bool success = FTX::FileSystem->isFile(filename) && simulation.loadState(filename, false);
			mStatus = (success ? "Loaded debug slot " : "Could not load debug slot ") + std::to_string(slot);
		}
		ImGui::SameLine();
		ImGui::Text("Debug slot %d", slot);
		ImGui::PopID();
	}

	if (ImGui::Button("Reload Last State"))
		simulation.reloadLastState();
	ImGui::SameLine();
	if (ImGui::Button("Reset Game"))
		simulation.resetState();
	ImGui::SameLine();
	if (ImGui::Button("Reload Scripts"))
		mStatus = simulation.triggerFullScriptsReload() ? "Scripts reloaded" : "Script reload failed";

	// Rewinding only works while the game recorder has data
	if (ImGui::Button("Pause + Rewind 1 s"))
		simulation.setRewind(60);
	ImGui::SameLine();
	if (ImGui::Button("Rewind 5 s"))
		simulation.setRewind(300);
	ImGui::SameLine();
	if (ImGui::Button("Rewind 30 s"))
		simulation.setRewind(1800);
}

void DebugToolsWindow::buildChaos()
{
	EmulatorInterface& emulator = Application::instance().getSimulation().getEmulatorInterface();

	ImGui::TextUnformatted("Random damage, very likely to crash. Scripts may overwrite the changes.");
	ImGui::SliderInt("Amount", &mCorruptCount, 1, 512, "%d", ImGuiSliderFlags_Logarithmic | ImGuiSliderFlags_AlwaysClamp);

	const auto randomize = [&](uint32 start, uint32 length)
	{
		for (int i = 0; i < mCorruptCount; ++i)
			emulator.writeMemory8(start + random32() % length, (uint8)random32());
	};

	if (ImGui::Button("Corrupt All RAM"))
		randomize(0xff0000, 0x10000);
	ImGui::SameLine();
	if (ImGui::Button("Corrupt Object RAM (B000-CFFF)"))
		randomize(0xffb000, 0x2000);

	if (ImGui::Button("Corrupt VRAM"))
	{
		for (int i = 0; i < mCorruptCount; ++i)
			emulator.writeVRam16((uint16)(random32() & 0xfffe), (uint16)random32());
	}
	ImGui::SameLine();
	if (ImGui::Button("Randomize Palette"))
	{
		Palette& palette = VideoOut::instance().getRenderParts().getPaletteManager().getMainPalette(0);
		for (int i = 0; i < 64; ++i)
			palette.setPaletteEntry((uint16)i, 0xff000000 | (random32() & 0x00ffffff));
	}
}

#endif
