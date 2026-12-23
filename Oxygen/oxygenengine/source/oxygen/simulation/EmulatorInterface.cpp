/*
*	Part of the Oxygen Engine / Sonic 3 A.I.R. software distribution.
*	Copyright (C) 2017-2026 by Eukaryot
*
*	Published under the GNU GPLv3 open source software license, see license.txt
*	or https://www.gnu.org/licenses/gpl-3.0.en.html
*/

#include "oxygen/pch.h"
#include "oxygen/simulation/EmulatorInterface.h"
#include "oxygen/application/Configuration.h"
#include "oxygen/application/GameProfile.h"
#include "oxygen/resources/RawDataCollection.h"
#include "oxygen/resources/ResourcesCache.h"


namespace emulatorinterface
{

	struct Internal : public RuntimeMemory
	{
	public:
		// Debugging
		std::vector<EmulatorInterface::Watch> mWatches;
		DebugNotificationInterface* mDebugNotificationInterface = nullptr;
		struct RamSnapshot
		{
			bool mValid = false;
			uint32 mOffset = 0;
			uint32 mSize = 0;
			std::vector<uint8> mData;
		};

		bool mSafeAbyssEnabled = false;
		uint8 mFallbackBuffer[64] = { 0 };
		uint32 mSafeAbyssRetriesThisFrame = 0;
		uint32 mSafeAbyssMaxRetriesPerFrame = 3;
		uint32 mLastInvalidAddress = 0;
		RamSnapshot mRamSnapshot;

		void captureRamSnapshot(uint32 ramOffset, uint32 size)
		{
			if (ramOffset >= sizeof(mRam) || size == 0)
				return;
			const uint32 clampedSize = std::min<uint32>(size, (uint32)sizeof(mRam) - ramOffset);
			mRamSnapshot.mOffset = ramOffset;
			mRamSnapshot.mSize = clampedSize;
			mRamSnapshot.mData.assign(&mRam[ramOffset], &mRam[ramOffset + clampedSize]);
			mRamSnapshot.mValid = true;
		}

		bool rollbackRamSnapshot()
		{
			if (!mRamSnapshot.mValid || mRamSnapshot.mData.empty())
				return false;
			memcpy(&mRam[mRamSnapshot.mOffset], mRamSnapshot.mData.data(), mRamSnapshot.mData.size());
			return true;
		}

	public:
		static constexpr uint32 SINK_SIZE = 0x400000;
		std::vector<uint8> mSink;	// Stand-in target for accesses that don't fit anywhere else

		uint8* getSink(uint32 size)
		{
			if (mSink.empty())
			{
				mSink.resize(SINK_SIZE);
				for (uint32 i = 0; i < SINK_SIZE; ++i)
					mSink[i] = (uint8)((i * 37) ^ (i >> 8));
			}
			// [SIGSEGV] A size above SINK_SIZE makes the caller run past this buffer
			RMX_SOFT_CHECK(size <= SINK_SIZE, "Access of " << rmx::hexString(size) << " bytes is larger than any buffer", );
			return mSink.data();
		}

		// Returns a pointer with at least "size" valid bytes behind it, wrapping the offset if needed
		FORCE_INLINE uint8* wrapIntoRegion(uint8* base, uint32 regionSize, uint32 offset, uint32 size)
		{
			if (size > regionSize)
				return getSink(size);
			if (offset > regionSize - size)
			{
				RMX_SOFT_ERROR("Wrapping out-of-range access of " << rmx::hexString(size) << " bytes at offset " << rmx::hexString(offset, 6), );
				offset %= (regionSize - size + 1);
			}
			return base + offset;
		}

		FORCE_INLINE bool isValidMemoryRegion(uint32 address, uint32 size)
		{
			address &= 0x00ffffff;
			if (address >= 0xff0000)
			{
				return ((address & 0x00ffff) + size <= sizeof(mRam));
			}
			else if (address < 0x400000)
			{
				return (address + size <= sizeof(mRom));
			}
			else if (address >= 0x800000 && address < 0x9000000)
			{
				return ((address & 0x0fffff) + size <= sizeof(mSharedMemory));
			}
			return false;
		}

		// Modes for "accessMemory" (i.e. possible template parameter values)
		#define MEMORY_MODE_READ      0		// Read access
		#define MEMORY_MODE_WRITE     1		// Write access without debugging support
		#define MEMORY_MODE_WRITE_DEV 2		// Write access with debugging support

		template<int MODE>
		FORCE_INLINE uint8* accessMemory(uint32 address, uint32 size)
		{
			address &= 0x00ffffff;
			if (address >= 0xff0000)
			{
				if (MODE == MEMORY_MODE_WRITE_DEV && !mWatches.empty())
					checkWatches(address, size);
				return wrapIntoRegion(mRam, (uint32)sizeof(mRam), address & 0x00ffff, size);
			}
			else if (address < 0x400000)
			{
				return wrapIntoRegion(mRom, (uint32)sizeof(mRom), address, size);
			}
			else if (address >= 0x800000 && address < 0x900000)
			{
				if (MODE == MEMORY_MODE_WRITE_DEV && !mWatches.empty())
					checkWatches(address, size);
				uint8* pointer = wrapIntoRegion(mSharedMemory, (uint32)sizeof(mSharedMemory), address & 0x0fffff, size);
				if (MODE != MEMORY_MODE_READ && size > 0 && size <= sizeof(mSharedMemory))
				{
					const uint32 offset = (uint32)(pointer - mSharedMemory);
					for (uint32 page = offset >> 14; page <= (offset + size - 1) >> 14; ++page)
						mSharedMemoryUsage |= (1ull << page);
				}
				return pointer;
			}
			else if (address >= 0xa00000 && address < 0xd00000)
			{
				if (MODE == MEMORY_MODE_WRITE_DEV && (address & 0xfffff0) == 0xc00000)
					RMX_SOFT_ERROR("Unhandled VDP memory write to address " << rmx::hexString(address, 6), );
				static uint64 dummy;
				dummy = 0;
				return (size <= sizeof(dummy)) ? (uint8*)&dummy : getSink(size);
			}
			else
			{
				mLastInvalidAddress = address;
				if (mSafeAbyssEnabled && size <= sizeof(mFallbackBuffer) && mSafeAbyssRetriesThisFrame < mSafeAbyssMaxRetriesPerFrame)
				{
					++mSafeAbyssRetriesThisFrame;
					memset(mFallbackBuffer, 0, sizeof(mFallbackBuffer));
					rollbackRamSnapshot();
					RMX_LOG_INFO("SafeAbyss intercepted invalid access at " << rmx::hexString(address, 6)
					<< " (" << rmx::hexString(size) << " bytes), retry " << mSafeAbyssRetriesThisFrame);
					return mFallbackBuffer;
				}
				RMX_SOFT_ERROR("Invalid memory access at " << rmx::hexString(address, 6) << " of " << rmx::hexString(size) << " bytes", );
				// Glitch mode: invalid writes trash RAM, invalid reads return ROM data
				if (MODE == MEMORY_MODE_READ)
					return wrapIntoRegion(mRom, (uint32)sizeof(mRom), address % (uint32)sizeof(mRom), size);
				return wrapIntoRegion(mRam, (uint32)sizeof(mRam), address & 0x00ffff, size);
			}
		}

	private:
		FORCE_INLINE void checkWatches(uint32 address, uint16 bytes)
		{
			if (nullptr != mDebugNotificationInterface)
			{
				address &= 0x00ffffff;
				for (size_t i = 0; i < mWatches.size(); ++i)
				{
					const EmulatorInterface::Watch& watch = mWatches[i];
					if (address + bytes > watch.mAddress && address < watch.mAddress + watch.mBytes)
					{
						mDebugNotificationInterface->onWatchTriggered(i, address, bytes);
					}
				}
			}
		}
	};

}


void RuntimeMemory::clear()
{
	// Reset ROM to unmodified version
	{
		const std::vector<uint8>& unmodifiedROM = ResourcesCache::instance().getUnmodifiedRom();
		if (!unmodifiedROM.empty())
			memcpy(mRom, &unmodifiedROM[0], unmodifiedROM.size());
		if (sizeof(mRom) > unmodifiedROM.size())
			memset(&mRom[unmodifiedROM.size()], 0, sizeof(mRom) - unmodifiedROM.size());
	}

	memset(mRam, 0, sizeof(mRam));
	memset(mVRam, 0, sizeof(mVRam));
	mVRamChangeBits.setAllBits();		// Count all VRAM as changed
	memset(mSharedMemory, 0, sizeof(mSharedMemory));
	mSharedMemoryUsage = 0;
	memset(mRegisters, 0, sizeof(mRegisters));
	mRegisters[15] = GameProfile::instance().mAsmStackRange.second;   // Initialization of A7 (just leaving it 0 is no good idea)
}

void RuntimeMemory::applyRomInjections()
{
	RawDataCollection::instance().applyRomInjections(mRom, sizeof(mRom));
}


EmulatorInterface::EmulatorInterface() :
	mInternal(*new emulatorinterface::Internal())
{
}

EmulatorInterface::~EmulatorInterface()
{
	delete &mInternal;
}

void EmulatorInterface::clear()
{
	mInternal.clear();
}

void EmulatorInterface::applyRomInjections()
{
	mInternal.applyRomInjections();
}

void EmulatorInterface::setDebugNotificationInterface(DebugNotificationInterface* debugNotificationInterface)
{
	mInternal.mDebugNotificationInterface = debugNotificationInterface;
}

RuntimeMemory& EmulatorInterface::getRuntimeMemory()
{
	return mInternal;
}

uint32 EmulatorInterface::getRomSize()
{
	return sizeof(mInternal.mRom);
}

// [SIGSEGV] These raw base pointers (ROM, RAM, shared, VRAM, VSRAM) are unchecked; callers must bound their own indexing
uint8* EmulatorInterface::getRom()
{
	return mInternal.mRom;
}

uint8* EmulatorInterface::getRam()
{
	return mInternal.mRam;
}

uint8* EmulatorInterface::getSharedMemory()
{
	return mInternal.mSharedMemory;
}

uint64 EmulatorInterface::getSharedMemoryUsage()
{
	return mInternal.mSharedMemoryUsage;
}

void EmulatorInterface::clearSharedMemory()
{
	memset(mInternal.mSharedMemory, 0, sizeof(mInternal.mSharedMemory));
	mInternal.mSharedMemoryUsage = 0;
}

bool EmulatorInterface::isValidMemoryRegion(uint32 address, uint32 size)
{
	return mInternal.isValidMemoryRegion(address, size);
}

// [SIGSEGV] Only "size" bytes are guaranteed; a caller that reads or writes more than it asked for can overrun
uint8* EmulatorInterface::getMemoryPointer(uint32 address, bool writeAccess, uint32 size)
{
	if (writeAccess)
		return mInternal.accessMemory<MEMORY_MODE_WRITE>(address, size);
	else
		return mInternal.accessMemory<MEMORY_MODE_READ>(address, size);
}

uint8 EmulatorInterface::readMemory8(uint32 address)
{
	return *mInternal.accessMemory<MEMORY_MODE_READ>(address, 1);
}

uint16 EmulatorInterface::readMemory16(uint32 address)
{
	const uint8* pointer = mInternal.accessMemory<MEMORY_MODE_READ>(address, 2);
	return rmx::readMemoryUnalignedSwapped<uint16>(pointer);
}

uint32 EmulatorInterface::readMemory32(uint32 address)
{
	const uint8* pointer = mInternal.accessMemory<MEMORY_MODE_READ>(address, 4);
	return rmx::readMemoryUnalignedSwapped<uint32>(pointer);
}

uint64 EmulatorInterface::readMemory64(uint32 address)
{
	const uint8* pointer = mInternal.accessMemory<MEMORY_MODE_READ>(address, 8);
	return rmx::readMemoryUnalignedSwapped<uint64>(pointer);
}

void EmulatorInterface::writeMemory8(uint32 address, uint8 value)
{
	*mInternal.accessMemory<MEMORY_MODE_WRITE>(address, 1) = value;
}

void EmulatorInterface::writeMemory16(uint32 address, uint16 value)
{
	uint16* mem = (uint16*)mInternal.accessMemory<MEMORY_MODE_WRITE>(address, 2);
	*mem = swapBytes16(value);
}

void EmulatorInterface::writeMemory32(uint32 address, uint32 value)
{
	uint32* mem = (uint32*)mInternal.accessMemory<MEMORY_MODE_WRITE>(address, 4);
	*mem = swapBytes32(value);
}

void EmulatorInterface::writeMemory64(uint32 address, uint64 value)
{
	// TODO: Check if the ARM byte alignment issue an Android (see "readMemory64") can happen here as well
	uint64* mem = (uint64*)mInternal.accessMemory<MEMORY_MODE_WRITE>(address, 8);
	*mem = swapBytes64(value);
}

void EmulatorInterface::writeMemory8_dev(uint32 address, uint8 value)
{
	*mInternal.accessMemory<MEMORY_MODE_WRITE_DEV>(address, 1) = value;
}

void EmulatorInterface::writeMemory16_dev(uint32 address, uint16 value)
{
	uint16* mem = (uint16*)mInternal.accessMemory<MEMORY_MODE_WRITE_DEV>(address, 2);
	*mem = swapBytes16(value);
}

void EmulatorInterface::writeMemory32_dev(uint32 address, uint32 value)
{
	uint32* mem = (uint32*)mInternal.accessMemory<MEMORY_MODE_WRITE_DEV>(address, 4);
	*mem = swapBytes32(value);
}

void EmulatorInterface::writeMemory64_dev(uint32 address, uint64 value)
{
	uint64* mem = (uint64*)mInternal.accessMemory<MEMORY_MODE_WRITE_DEV>(address, 8);
	*mem = swapBytes64(value);
}

uint32& EmulatorInterface::getRegister(size_t index)
{
	return mInternal.mRegisters[index & 15];
}

uint32& EmulatorInterface::getRegister(Register reg)
{
	return getRegister((size_t)reg);
}

bool EmulatorInterface::getFlagZ()
{
	return mInternal.mFlagZ;
}

bool EmulatorInterface::getFlagN()
{
	return mInternal.mFlagN;
}

void EmulatorInterface::setFlagZ(bool value)
{
	mInternal.mFlagZ = value;
}

void EmulatorInterface::setFlagN(bool value)
{
	mInternal.mFlagN = value;
}

uint8* EmulatorInterface::getVRam()
{
	return mInternal.mVRam;
}

uint16 EmulatorInterface::readVRam16(uint16 vramAddress)
{
	return *(uint16*)(mInternal.mVRam + std::min<uint32>(vramAddress, 0xfffe));
}

void EmulatorInterface::writeVRam16(uint16 vramAddress, uint16 value)
{
	vramAddress = (uint16)std::min<uint32>(vramAddress, 0xfffe);
	uint16* dst = (uint16*)(mInternal.mVRam + vramAddress);
	*dst = value;

	// Mark as changed
	mInternal.mVRamChangeBits.setBit(vramAddress >> 5);
}

void EmulatorInterface::fillVRam(uint16 vramAddress, uint16 fillValue, uint16 bytes)
{
	if (bytes == 0)
		return;

	// Wraps around at the end of VRAM
	const uint8* fill = (const uint8*)&fillValue;
	for (uint32 i = 0; i < bytes; ++i)
	{
		const uint16 target = (uint16)(vramAddress + i);
		mInternal.mVRam[target] = fill[i & 1];
		mInternal.mVRamChangeBits.setBit(target >> 5);
	}
	if (bytes & 1)
	{
		const uint16 target = (uint16)(vramAddress + bytes);
		mInternal.mVRam[target] = fill[1];
		mInternal.mVRamChangeBits.setBit(target >> 5);
	}
}

void EmulatorInterface::copyFromMemoryToVRam(uint16 vramAddress, uint32 sourceAddress, uint16 bytes)
{
	if (bytes == 0)
		return;

	const uint8* src = mInternal.accessMemory<MEMORY_MODE_READ>(sourceAddress, bytes);
	// Byte-swapped copy, wrapping around at the end of VRAM
	for (uint32 i = 0; i + 1 < bytes; i += 2)
	{
		const uint16 first = (uint16)(vramAddress + i);
		const uint16 second = (uint16)(vramAddress + i + 1);
		mInternal.mVRam[first] = src[i + 1];
		mInternal.mVRam[second] = src[i];
		mInternal.mVRamChangeBits.setBit(first >> 5);
		mInternal.mVRamChangeBits.setBit(second >> 5);
	}
}

BitArray<0x800>& EmulatorInterface::getVRamChangeBits()
{
	return mInternal.mVRamChangeBits;
}

uint16* EmulatorInterface::getVSRam()
{
	return mInternal.mVSRam;
}

std::vector<EmulatorInterface::Watch>& EmulatorInterface::getWatches()
{
	return mInternal.mWatches;
}
void EmulatorInterface::setSafeAbyssMode(bool enabled) { mInternal.mSafeAbyssEnabled = enabled; }
bool EmulatorInterface::isSafeAbyssMode() const { return mInternal.mSafeAbyssEnabled; }
void EmulatorInterface::resetSafeAbyssFrameCounter() { mInternal.mSafeAbyssRetriesThisFrame = 0; }
uint32 EmulatorInterface::getSafeAbyssRetriesThisFrame() const { return mInternal.mSafeAbyssRetriesThisFrame; }
uint32 EmulatorInterface::getLastInvalidAddress() const { return mInternal.mLastInvalidAddress; }
void EmulatorInterface::captureRamSnapshotRegion(uint32 ramOffset, uint32 size) { mInternal.captureRamSnapshot(ramOffset, size); }
bool EmulatorInterface::rollbackRamSnapshot() { return mInternal.rollbackRamSnapshot(); }

void EmulatorInterface::getDirectAccessSpecialization(SpecializationResult& outResult, uint64 address, size_t size, bool writeAccess)
{
	outResult.mSwapBytes = true;
	address &= 0x00ffffff;
	if (address >= 0xff0000)
	{
		address &= 0x00ffff;
		if (address + size > sizeof(mInternal.mRam))
		{
			RMX_SOFT_ERROR("Too large memory " << (writeAccess ? "write" : "read") << " access of " << rmx::hexString(size) << " bytes at RAM address " << rmx::hexString(0xffff0000 + address, 6), );
			outResult.mResult = SpecializationResult::Result::INVALID_ACCESS;
		}
		else
		{
			outResult.mResult = SpecializationResult::Result::HAS_SPECIALIZATION;
			outResult.mDirectAccessPointer = &mInternal.mRam[address];
		}
	}
	else if (address < 0x400000)
	{
		if (address + size > sizeof(mInternal.mRom))
		{
			RMX_SOFT_ERROR("Too large memory " << (writeAccess ? "write" : "read") << " access of " << rmx::hexString(size) << " bytes at ROM address " << rmx::hexString(address, 6), );
			outResult.mResult = SpecializationResult::Result::INVALID_ACCESS;
		}
		else
		{
			outResult.mResult = SpecializationResult::Result::HAS_SPECIALIZATION;
			outResult.mDirectAccessPointer = &mInternal.mRom[address];
		}
	}
	else if (address >= 0x800000 && address < 0x900000)
	{
		address &= 0x0fffff;
		if (address + size > sizeof(mInternal.mSharedMemory))
		{
			RMX_SOFT_ERROR("Too large memory " << (writeAccess ? "write" : "read") << " access of " << rmx::hexString(size) << " bytes at shared memory address " << rmx::hexString(0x800000 + address, 6), );
			outResult.mResult = SpecializationResult::Result::INVALID_ACCESS;
		}
		else
		{
			// Write access is not supported because mSharedMemoryUsage can't be updated this way
			if (writeAccess)
			{
				outResult.mResult = SpecializationResult::Result::NO_SPECIALIZATION;
				return;
			}

			outResult.mResult = SpecializationResult::Result::HAS_SPECIALIZATION;
			outResult.mDirectAccessPointer = &mInternal.mSharedMemory[address];
		}
	}
	else if (address >= 0xa00000 && address < 0xd00000)
	{
		outResult.mResult = SpecializationResult::Result::NO_SPECIALIZATION;
	}
	else
	{
		if (mInternal.mSafeAbyssEnabled)
		{
			mInternal.mLastInvalidAddress = (uint32)address;
			outResult.mResult = SpecializationResult::Result::NO_SPECIALIZATION;
			return;
		}
		RMX_SOFT_ERROR("Invalid memory access at " << rmx::hexString(address, 6) << " of " << rmx::hexString(size) << " bytes", );
		outResult.mResult = SpecializationResult::Result::INVALID_ACCESS;
	}
}


uint8* EmulatorInterfaceDev::getMemoryPointer(uint32 address, bool writeAccess, uint32 size)
{
	if (writeAccess)
	{
		return mInternal.accessMemory<MEMORY_MODE_WRITE_DEV>(address, size);
	}
	else
	{
		return mInternal.accessMemory<MEMORY_MODE_READ>(address, size);
	}
}

void EmulatorInterfaceDev::getDirectAccessSpecialization(SpecializationResult& outResult, uint64 address, size_t size, bool writeAccess)
{
	if (writeAccess)
	{
		// No specialization for write access, as this would not trigger debug watches
		outResult.mResult = SpecializationResult::Result::NO_SPECIALIZATION;
	}
	else
	{
		// Use base implementation for read access
		EmulatorInterface::getDirectAccessSpecialization(outResult, address, size, writeAccess);
	}
}
