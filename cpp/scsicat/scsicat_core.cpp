#include "scsicat/scsicat_core.h"
#include "hal/gpiobus_factory.h"
#include "hal/systimer.h"
#include "controllers/controller_manager.h"
#include "shared/piscsi_exceptions.h"
#include "shared/piscsi_util.h"
#include <spdlog/spdlog.h>
#include <filesystem>
#include <chrono>
#include <csignal>
#include <cstddef>
#include <cstring>
#include <fstream>
#include <iostream>
#include <sstream>
#include <unistd.h>

using namespace std;
using namespace filesystem;
using namespace spdlog;
using namespace scsi_defs;
using namespace piscsi_util;

void
ScsiCat::CleanUp (void)
{
	if (bus)
		bus->Cleanup ();
}

void
ScsiCat::TerminationHandler (int)
{
	CleanUp ();
}

bool
ScsiCat::Banner (span<char *> args) const
{
	if (args.size () < 2
	    || string (args[1]) == "-h"
	    || string (args[1]) == "--help") {
		cout << "Usage:\n"
		     << "cat file | " << args[0] << " -i BID -t ID[:LUN] -w <cdbdata in hex>\n"
		     << args[0] << " -i BID -t ID[:LUN] -r <cdbdata in hex> > file\n\n"
		     << " ID is the target device ID (0-" << (ControllerManager::GetScsiIdMax() - 1) << ").\n"
		     << " LUN is the optional target device LUN (0-" << (ControllerManager::GetScsiLunMax() -1 ) << ")."
		     << " Default is 0.\n"
		     << " BID is the PiSCSI board ID (0-7). Default is 7.\n"
		     << " FILE is the dump file path.\n\n"
		     << "See the scsidump man page for all supported parameters\n"
		     << flush;

		return false;
	}

	return true;
}

bool
ScsiCat::Init (void) const
{
	/* Signal handler for cleaning up.  */
	struct sigaction termination_handler;

	sigemptyset (&termination_handler.sa_mask);
	termination_handler.sa_handler = TerminationHandler;
	termination_handler.sa_flags = 0;
	sigaction (SIGTERM, &termination_handler, nullptr);
	signal (SIGPIPE, SIG_IGN);

	bus = GPIOBUS_Factory::Create (BUS::mode_e::INITIATOR);

	return bus != nullptr;
}

void
ScsiCat::ParseArguments (span<char *> args)
{
	int opt;
	uint32_t size = 0;

	opterr = 0;
	while ((opt = getopt (static_cast<int> (args.size ()), args.data (), "i:t:s:rw")) != -1) {
		switch (opt) {
			case 'i':
				if (! GetAsUnsignedInt (optarg, initiator_id) || initiator_id > 7)
					throw parser_exception ("Invalid PiSCSI board ID " + to_string (initiator_id) + " (0-7)");
				break;

			case 't':
				if (const string error = ProcessId (optarg, target_id, target_lun); ! error.empty ())
					throw parser_exception (error);
				break;

			case 'r':
				do_read_p = true;
				break;

			case 'w':
				do_write_p = true;
				break;

			case 's':
				size = strtoul (optarg, nullptr, 0);
				break;

			default:
				break;
		}
	}

	/* Slurp further arguments as CDB.  */
	for (unsigned int i = optind; i < args.size (); i++)
		cdb.push_back (static_cast<uint8_t> (strtoul (args.data()[i], nullptr, 0)));

	if (target_id == -1)
		throw parser_exception ("You must supply a SCSI -t(arget) ID[:LUN]");
	if (! do_read_p && ! do_write_p)
		throw parser_exception ("You must either do -r(ead) or -w(rite)");
	if (do_read_p) {
		if (size == 0)
			throw parser_exception ("If you want to -r(ead), you have to know the -s(ize) you want to read.");
		buffer.resize (size);
	}
	if (do_write_p) {
		buffer = vector<uint8_t> (std::istreambuf_iterator<char> (std::cin),
		                          std::istreambuf_iterator<char> ());
	}

	return;
}

void
ScsiCat::WaitForPhase (phase_t phase) const
{
	spdlog::debug (string("Waiting for ") + BUS::GetPhaseStrRaw (phase) + " phase");

	/* Timeout (3000ms).  */
	const uint32_t now = SysTimer::GetTimerLow();
	while ((SysTimer::GetTimerLow() - now) < 3'000'000) {
		bus->Acquire ();
		if (bus->GetREQ () && bus->GetPhase () == phase)
			return;
	}

	throw phase_exception ("Expected " + string (BUS::GetPhaseStrRaw (phase)) + " phase, actual phase is " +
	                       string (BUS::GetPhaseStrRaw (bus->GetPhase ())));
}

void
ScsiCat::Selection (void) const
{
	/* Set initiator and target ID.  */
	auto data = static_cast<byte> (1 << initiator_id);

	data |= static_cast<byte> (1 << target_id);
	bus->SetDAT (static_cast<uint8_t> (data));
	bus->SetSEL (true);
	WaitForBusy ();
	bus->SetSEL (false);

	return;
}

void
ScsiCat::Command (vector<uint8_t> &cdb) const
{
	spdlog::debug ("Executing " + command_mapping.find(static_cast<scsi_command>(cdb[0]))->second.second);

	Selection ();
	WaitForPhase (phase_t::command);

	if (static_cast<int> (cdb.size ())
	    != bus->SendHandShake (cdb.data (), static_cast<int> (cdb.size ()), BUS::SEND_NO_DELAY)) {
		BusFree ();
		throw phase_exception (command_mapping.find(static_cast<scsi_command>(cdb[0]))->second.second + string (" failed"));
	}

	return;
}

void
ScsiCat::DataIn ()
{
	WaitForPhase (phase_t::datain);

	if (! bus->ReceiveHandShake (buffer.data (), buffer.size ()))
		throw phase_exception ("DATA IN failed");

	return;
}

void
ScsiCat::DataOut (void)
{
	WaitForPhase (phase_t::dataout);

	if (! bus->SendHandShake (buffer.data (), buffer.size (), BUS::SEND_NO_DELAY))
		throw phase_exception ("DATA OUT failed");

	return;
}

void
ScsiCat::Status (void) const
{
	array<uint8_t, 256> buf;

	WaitForPhase (phase_t::status);

	if (bus->ReceiveHandShake (buf.data (), 1) != 1)
		throw phase_exception("STATUS failed");

	return;
}

void ScsiCat::MessageIn (void) const
{
	array<uint8_t, 256> buf;

	WaitForPhase (phase_t::msgin);

	if (bus->ReceiveHandShake (buf.data (), 1) != 1)
		throw phase_exception("MESSAGE IN failed");

	return;
}

void
ScsiCat::BusFree (void) const
{
	bus->Reset ();

	return;
}

void
ScsiCat::ExecuteCdb (void)
{
	Command (cdb);
	if (do_write_p)
		DataOut ();
	if (do_read_p)
		DataIn ();
	Status ();
	MessageIn ();
	BusFree ();

	return;
}

void
ScsiCat::WaitForBusy (void) const
{
	/* Wait for busy for up to 2 sec.  */
	int count = 10000;

	do {
		/* Wait 20 ms.  */
		const timespec ts = {.tv_sec = 0, .tv_nsec = 20 * 1000};
		nanosleep (&ts, nullptr);
		bus->Acquire ();
		if (bus->GetBSY())
			break;
	} while (count--);

	/* Success if the target is busy.  */
	if (! bus->GetBSY ())
		throw phase_exception ("SELECTION failed");

	return;
}

int
ScsiCat::run (span<char *> args)
{
	spdlog::set_level (spdlog::level::err);

	if (! Banner (args))
		return EXIT_SUCCESS;

	try {
		ParseArguments (args);
	} catch (const parser_exception &e) {
		cerr << "Error: " << e.what() << endl;
		return EXIT_FAILURE;
	}

	if (getuid ()) {
		cerr << "Error: GPIO bus access requires root permissions. Are you running as root?" << endl;
		return EXIT_FAILURE;
	}

#ifndef USE_SEL_EVENT_ENABLE
	cerr << "Error: No PiSCSI hardware support" << endl;
	return EXIT_FAILURE;
#endif

	if (! Init ()) {
		cerr << "Error: Can't initialize bus" << endl;
		return EXIT_FAILURE;
	}

	try {
		ExecuteCdb ();
		if (do_read_p)
			std::cout.write (reinterpret_cast<const char*> (buffer.data ()),
			                 buffer.size ());
	} catch (const phase_exception &e) {
		cerr << "Error: " << e.what() << endl;
		CleanUp();
		return EXIT_FAILURE;
	}

	CleanUp ();

	return EXIT_SUCCESS;
}
