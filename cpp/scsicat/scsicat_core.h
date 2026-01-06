#pragma once

#include "hal/bus.h"
#include <memory>
#include <string>
#include <span>
#include <vector>
#include <unordered_map>
#include <stdexcept>

using namespace std;

class phase_exception: public runtime_error
{
	using runtime_error::runtime_error;
};

class ScsiCat
{
public:
	ScsiCat (void)  = default;
	~ScsiCat (void) = default;

	int run (const span<char *>);

private:
	bool Banner (span<char *>) const;
	bool Init (void) const;
	void ParseArguments (span<char *>);
	void WaitForPhase (phase_t) const;
	void Selection (void) const;
	void Command (vector<uint8_t>&) const;
	void DataIn (void);
	void DataOut (void);
	void Status () const;
	void MessageIn () const;
	void BusFree () const;
	void WaitForBusy () const;
	void ExecuteCdb (void);

	static void CleanUp();
	static void TerminationHandler(int);

	/* A static instance is needed because of the signal handler.  */
	static inline unique_ptr<BUS> bus;

	/* Operation.  */
	bool do_read_p = false;
	bool do_write_p = false;

	/* SCSI IDs.  */
	int target_id = -1;
	int target_lun = 0;
	int initiator_id = 7;

	/* Buffers.  */
	vector<uint8_t> cdb;
	vector<uint8_t> buffer;
};
