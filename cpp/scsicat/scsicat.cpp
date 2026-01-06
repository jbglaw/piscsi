/* scsicat - a simple utility to issue any SCSI commands.  */
#include "scsicat/scsicat_core.h"

using namespace std;

int
main (int argc, char *argv[])
{
	vector<char *> args(argv, argv + argc);

	return ScsiCat().run (args);
}
