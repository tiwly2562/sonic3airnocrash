/*
*	Part of the Oxygen Engine / Sonic 3 A.I.R. software distribution.
*	Copyright (C) 2017-2026 by Eukaryot
*
*	Published under the GNU GPLv3 open source software license, see license.txt
*	or https://www.gnu.org/licenses/gpl-3.0.en.html
*/

#pragma once

#include "oxygen/menu/imgui/ImGuiDefinitions.h"

#if defined(SUPPORT_IMGUI)

#include "oxygen/menu/devmode/DevModeWindowBase.h"


class DebugToolsWindow : public DevModeWindowBase
{
public:
	DebugToolsWindow();

	virtual bool buildWindow() override;
	virtual void buildContent() override;

private:
	struct Freeze
	{
		uint32 mAddress = 0;
		uint32 mValue = 0;
		int mSize = 0;		// 1, 2 or 4 bytes
		bool mActive = true;
	};

	struct Candidate
	{
		uint32 mOffset = 0;		// Offset inside RAM
		uint32 mLastValue = 0;
	};

private:
	void buildInfo();
	void buildDumps();
	void buildRamSearch();
	void buildMemory();
	void buildRegisters();
	void buildSimulationTools();
	void buildChaos();

private:
	bool mAcceptedRisk = false;

	uint32 mAddress = 0xfffe00;
	uint32 mValue = 0;
	int mSizeIndex = 0;
	std::vector<Freeze> mFreezes;

	std::vector<Candidate> mCandidates;
	uint32 mSearchValue = 0;
	int mSearchSizeIndex = 0;

	int mCorruptCount = 16;
	std::string mStatus;
};

#endif
