//
// m1120-printer-app.c
//
// A CUPS Printer Application (using the PAPPL framework) for the HP
// LaserJet M1120 MFP. This makes the printer show up as a normal,
// driverless IPP printer in macOS's Printers & Scanners (and any other
// IPP/AirPrint-aware client), with no dependency on CUPS filter/backend
// directories that SIP locks down on modern macOS.
//
// Architecture:
//   PAPPL rasterizes incoming PDF/etc jobs itself and hands us plain
//   1-bit-per-pixel scanlines via rwriteline_cb -- no Ghostscript needed
//   in this program. We accumulate each page as a standard raw PBM
//   ("P4") image into a per-job temp file, and at end-of-job hand the
//   whole multi-page PBM stream to the existing, already-verified-working
//   `foo2xqx` binary (from the foo2zjs project), then stream its XQX
//   output straight to the printer via papplDeviceWrite(). PAPPL's
//   built-in USB device layer already claims interface 1 (the standard
//   USB Printer Class interface) automatically -- the specific interface
//   confirmed working on real M1120 hardware -- so no custom libusb code
//   is needed here either.
//
// Build (macOS, after `brew install pappl`):
//   See README.md in this project for full instructions.
//
// Based on the callback structure of michaelrsweet/hp-printer-app
// (Apache License 2.0), simplified to a single fixed monochrome driver.
//

#include <pappl/pappl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>


//
// Path to the foo2xqx binary. Adjust if you installed it elsewhere.
// Set at build time with -DFOO2XQX_PATH=\"/some/path\" to override.
//
#ifndef FOO2XQX_PATH
#  define FOO2XQX_PATH "/usr/local/libexec/m1120-printer-app/foo2xqx"
#endif


//
// Per-job data...
//

typedef struct m1120_job_data_s
{
  FILE	*pbmfile;			// Accumulator file for this job's
					// pages, in raw PBM ("P4") format
  char	pbmpath[1024];			// Path to the above temp file
} m1120_job_data_t;


//
// Local functions...
//

static const char	*m1120_autoadd(const char *device_info, const char *device_uri, const char *device_id, void *data);
static bool		m1120_driver_cb(pappl_system_t *system, const char *driver_name, const char *device_uri, const char *device_id, pappl_pr_driver_data_t *driver_data, ipp_t **driver_attrs, void *data);
static bool		m1120_rendjob(pappl_job_t *job, pappl_pr_options_t *options, pappl_device_t *device);
static bool		m1120_rendpage(pappl_job_t *job, pappl_pr_options_t *options, pappl_device_t *device, unsigned page);
static bool		m1120_rstartjob(pappl_job_t *job, pappl_pr_options_t *options, pappl_device_t *device);
static bool		m1120_rstartpage(pappl_job_t *job, pappl_pr_options_t *options, pappl_device_t *device, unsigned page);
static bool		m1120_rwriteline(pappl_job_t *job, pappl_pr_options_t *options, pappl_device_t *device, unsigned y, const unsigned char *line);
static bool		m1120_status(pappl_printer_t *printer);


//
// Driver list -- just the one, fixed driver for this printer.
//

static pappl_pr_driver_t m1120_drivers[1] =
{
  { "hp_m1120", "HP LaserJet M1120 MFP", NULL, NULL }
};


//
// Supported media -- the M1120 spec sheet lists Letter and A4 as its
// primary supported sizes; add more here if your unit/tray supports
// them (envelopes, legal, etc. -- untested).
//

static const char * const m1120_media[] =
{
  "na_letter_8.5x11in",
  "iso_a4_210x297mm"
};


//
// 'main()' - Main entry point.
//

int
main(int  argc,				// I - Number of command-line arguments
     char *argv[])			// I - Command-line arguments
{
  return (papplMainloop(argc, argv,
                        "1.0",
                        "Custom Printer Application for the HP LaserJet "
                        "M1120 MFP, built from a reverse-engineered "
                        "USB print pipeline. Not affiliated with HP.",
                        (int)(sizeof(m1120_drivers) / sizeof(m1120_drivers[0])),
                        m1120_drivers, m1120_autoadd, m1120_driver_cb,
                        /*subcmd_name*/NULL, /*subcmd_cb*/NULL,
                        /*system_cb*/NULL,
                        /*usage_cb*/NULL,
                        /*data*/NULL));
}


//
// 'm1120_autoadd()' - Identify whether a discovered USB device is our
// M1120, by looking at its IEEE-1284 device ID string.
//

static const char *			// O - Driver name or `NULL` for none
m1120_autoadd(const char *device_info,	// I - Device name (unused)
              const char *device_uri,	// I - Device URI (unused)
              const char *device_id,	// I - IEEE-1284 device ID
              void       *data)	// I - Callback data (unused)
{
  const char	*ret = NULL;		// Return value
  int		num_did;		// Number of device ID key/value pairs
  cups_option_t	*did;			// Device ID key/value pairs
  const char	*mdl;			// MODEL/MDL value

  (void)device_info;
  (void)device_uri;
  (void)data;

  num_did = papplDeviceParseID(device_id, &did);

  if ((mdl = cupsGetOption("MODEL", num_did, did)) == NULL)
    mdl = cupsGetOption("MDL", num_did, did);

  // Match specifically on "M1120" so this Printer Application doesn't
  // try to claim other HP printers it has no idea how to drive.
  if (mdl && strstr(mdl, "M1120"))
    ret = "hp_m1120";

  cupsFreeOptions(num_did, did);

  return (ret);
}


//
// 'm1120_driver_cb()' - Populate driver capabilities for the M1120.
//

static bool				// O - `true` on success
m1120_driver_cb(
    pappl_system_t         *system,	// I - System (unused)
    const char             *driver_name,// I - Driver name (unused, only one)
    const char             *device_uri,	// I - Device URI (unused)
    const char             *device_id,	// I - Device ID (unused)
    pappl_pr_driver_data_t *driver_data,// O - Driver data
    ipp_t                  **driver_attrs,
					// O - Driver attributes (unused)
    void                   *data)	// I - Callback data (unused)
{
  (void)system;
  (void)driver_name;
  (void)device_uri;
  (void)device_id;
  (void)data;

  if (driver_attrs)
    *driver_attrs = NULL;

  // Raster callbacks -- no printfile_cb, since we always want PAPPL to
  // rasterize for us rather than trying to accept "raw" pre-formatted
  // jobs (the M1120 has no PCL/PostScript interpreter to hand those to
  // anyway -- it's a host-based printer).
  driver_data->rstartjob_cb  = m1120_rstartjob;
  driver_data->rstartpage_cb = m1120_rstartpage;
  driver_data->rwriteline_cb = m1120_rwriteline;
  driver_data->rendpage_cb   = m1120_rendpage;
  driver_data->rendjob_cb    = m1120_rendjob;
  driver_data->status_cb     = m1120_status;

  driver_data->has_supplies  = false;	// Not implemented -- see README

  strncpy(driver_data->make_and_model, "HP LaserJet M1120 MFP",
          sizeof(driver_data->make_and_model) - 1);

  driver_data->ppm = 19;		// From HP's published spec sheet

  // The printer is monochrome-only, 1 bit per pixel, fixed at 600x600
  // (its actual max resolution -- see README for why this matters).
  driver_data->raster_types      = PAPPL_RASTER_TYPE_BLACK_1;
  driver_data->force_raster_type = PAPPL_RASTER_TYPE_BLACK_1;
  driver_data->color_supported   = PAPPL_COLOR_MODE_MONOCHROME;
  driver_data->color_default     = PAPPL_COLOR_MODE_MONOCHROME;

  driver_data->num_resolution = 1;
  driver_data->x_resolution[0] = 600;
  driver_data->y_resolution[0] = 600;
  driver_data->x_default = 600;
  driver_data->y_default = 600;

  // No duplex hardware.
  driver_data->sides_supported = PAPPL_SIDES_ONE_SIDED;
  driver_data->sides_default   = PAPPL_SIDES_ONE_SIDED;

  driver_data->orient_default  = IPP_ORIENT_NONE;
  driver_data->quality_default = IPP_QUALITY_NORMAL;

  // Media -- margins here are conservative estimates, not measured
  // against real hardware. Tune these if output is offset/clipped.
  driver_data->num_media = (size_t)(sizeof(m1120_media) / sizeof(m1120_media[0]));
  memcpy(driver_data->media, m1120_media, sizeof(m1120_media));

  driver_data->borderless   = false;
  driver_data->left_right   = 423;	// ~4.2mm, typical laser printer margin
  driver_data->bottom_top   = 423;

  strncpy(driver_data->media_default.size_name, "na_letter_8.5x11in",
          sizeof(driver_data->media_default.size_name) - 1);
  driver_data->media_default.size_width  = 21590;	// 8.5in in hundredths mm
  driver_data->media_default.size_length = 27940;	// 11in in hundredths mm
  driver_data->media_default.bottom_margin = driver_data->bottom_top;
  driver_data->media_default.top_margin    = driver_data->bottom_top;
  driver_data->media_default.left_margin   = driver_data->left_right;
  driver_data->media_default.right_margin  = driver_data->left_right;
  strncpy(driver_data->media_default.source, "default",
          sizeof(driver_data->media_default.source) - 1);
  strncpy(driver_data->media_default.type, "stationery",
          sizeof(driver_data->media_default.type) - 1);

  driver_data->num_source = 1;
  driver_data->source[0] = "default";
  driver_data->media_ready[0] = driver_data->media_default;

  driver_data->num_type = 1;
  driver_data->type[0] = "stationery";

  return (true);
}


//
// 'm1120_rstartjob()' - Start a job: open a temp file to accumulate
// this job's pages as a raw multi-page PBM stream.
//

static bool
m1120_rstartjob(
    pappl_job_t        *job,
    pappl_pr_options_t *options,
    pappl_device_t     *device)
{
  m1120_job_data_t *jd = (m1120_job_data_t *)calloc(1, sizeof(m1120_job_data_t));
  int fd;

  (void)options;
  (void)device;

  if (!jd)
  {
    papplJobSetReasons(job, PAPPL_JREASON_ERRORS_DETECTED, PAPPL_JREASON_NONE);
    return (false);
  }

  strncpy(jd->pbmpath, "/tmp/m1120-job-XXXXXX", sizeof(jd->pbmpath) - 1);
  fd = mkstemp(jd->pbmpath);
  if (fd < 0)
  {
    papplLogJob(job, PAPPL_LOGLEVEL_ERROR, "Unable to create temp file: %s", strerror(errno));
    free(jd);
    return (false);
  }

  jd->pbmfile = fdopen(fd, "wb");
  if (!jd->pbmfile)
  {
    close(fd);
    unlink(jd->pbmpath);
    free(jd);
    return (false);
  }

  papplJobSetData(job, jd);

  return (true);
}


//
// 'm1120_rstartpage()' - Start a page: write this page's PBM header.
//

static bool
m1120_rstartpage(
    pappl_job_t        *job,
    pappl_pr_options_t *options,
    pappl_device_t     *device,
    unsigned           page)
{
  m1120_job_data_t *jd = (m1120_job_data_t *)papplJobGetData(job);
  cups_page_header_t *header = &(options->header);

  (void)device;
  (void)page;

  if (!jd || !jd->pbmfile)
    return (false);

  // Standard raw-PBM ("P4") header: magic, whitespace, width, whitespace,
  // height, single whitespace, then packed 1-bit-per-pixel binary data
  // follows immediately. This is exactly the format foo2xqx expects and
  // the same format Ghostscript's pbmraw device produces.
  fprintf(jd->pbmfile, "P4\n%u %u\n", header->cupsWidth, header->cupsHeight);

  return (true);
}


//
// 'm1120_rwriteline()' - Write one scanline of the current page.
//

static bool
m1120_rwriteline(
    pappl_job_t         *job,
    pappl_pr_options_t  *options,
    pappl_device_t      *device,
    unsigned            y,
    const unsigned char *line)
{
  m1120_job_data_t *jd = (m1120_job_data_t *)papplJobGetData(job);

  (void)device;
  (void)y;

  if (!jd || !jd->pbmfile)
    return (false);

  // NOTE: PBM's "1 = black" convention is assumed to match PAPPL's
  // PAPPL_RASTER_TYPE_BLACK_1 bit polarity here. This has NOT been
  // verified against real hardware yet -- if a test print comes out
  // fully inverted (mostly black instead of mostly white), invert each
  // byte here (line[i] = ~line[i]) as the fix.
  fwrite(line, 1, options->header.cupsBytesPerLine, jd->pbmfile);

  return (true);
}


//
// 'm1120_rendpage()' - End a page. Nothing to do -- the page is already
// fully written into the job's accumulator file.
//

static bool
m1120_rendpage(
    pappl_job_t        *job,
    pappl_pr_options_t *options,
    pappl_device_t     *device,
    unsigned           page)
{
  (void)job;
  (void)options;
  (void)device;
  (void)page;

  return (true);
}


//
// 'm1120_rendjob()' - End the job: hand the accumulated multi-page PBM
// stream to foo2xqx, and stream its XQX output straight to the printer.
//

static bool
m1120_rendjob(
    pappl_job_t        *job,
    pappl_pr_options_t *options,
    pappl_device_t     *device)
{
  m1120_job_data_t *jd = (m1120_job_data_t *)papplJobGetData(job);
  char		cmd[2048];		// foo2xqx command line
  FILE		*xqxout;		// foo2xqx's stdout, via popen
  unsigned char	buf[65536];		// Transfer buffer
  size_t	n;			// Bytes read from foo2xqx
  bool		ok = true;

  (void)options;

  if (!jd)
    return (false);

  if (jd->pbmfile)
    fclose(jd->pbmfile);

  // Fixed page geometry matching the M1120's actual max resolution
  // (600x600 dpi -- see README for why 1200x600 silently fails on this
  // model) and Letter paper. TODO: vary -g/-p based on options->header
  // media size if you need A4 or other sizes to print correctly --
  // right now every job is encoded assuming Letter regardless of the
  // media selected in the print dialog.
  snprintf(cmd, sizeof(cmd),
           "'%s' -r600x600 -g5100x6600 -p1 < '%s'",
           FOO2XQX_PATH, jd->pbmpath);

  papplLogJob(job, PAPPL_LOGLEVEL_DEBUG, "Running: %s", cmd);

  xqxout = popen(cmd, "r");
  if (!xqxout)
  {
    papplLogJob(job, PAPPL_LOGLEVEL_ERROR, "Unable to run foo2xqx: %s", strerror(errno));
    unlink(jd->pbmpath);
    free(jd);
    return (false);
  }

  while ((n = fread(buf, 1, sizeof(buf), xqxout)) > 0)
  {
    if (papplDeviceWrite(device, buf, n) < 0)
    {
      papplLogJob(job, PAPPL_LOGLEVEL_ERROR, "papplDeviceWrite failed: %s", strerror(errno));
      ok = false;
      break;
    }
  }

  pclose(xqxout);
  unlink(jd->pbmpath);
  free(jd);

  return (ok);
}


//
// 'm1120_status()' - Update printer status.
//
// Not implemented -- this printer's bidirectional status reporting
// (paper out, cover open, etc.) hasn't been explored yet. PAPPL will
// just show the printer as "idle"/"ready" whenever it isn't actively
// printing. See README for how to extend this.
//

static bool
m1120_status(pappl_printer_t *printer)
{
  (void)printer;

  return (true);
}
