#include "nix-prefs.h"

#include <stdio.h>
#include <stdlib.h>
#include <unistd.h>
#include <sys/types.h>
#include <pwd.h>
#include <string.h>
#include <string>

// The override set by --prefs, or NULL for ~/.aiie. Owned here and
// never freed: it lives as long as the process does.
static char *g_prefsPathOverride = NULL;

void NixPrefs::setPath(const char *path)
{
  if (g_prefsPathOverride)
    free(g_prefsPathOverride);
  g_prefsPathOverride = (path && *path) ? strdup(path) : NULL;
}

std::string NixPrefs::path(const char *suffix)
{
  std::string p;
  if (g_prefsPathOverride) {
    p = g_prefsPathOverride;
  } else {
    struct passwd *pw = getpwuid(getuid());
    p = std::string(pw->pw_dir) + "/.aiie";
  }
  return p + suffix;
}

NixPrefs::NixPrefs()
{
  prefsFilePath = strdup(path("").c_str());
}

NixPrefs::~NixPrefs()
{
  if (prefsFilePath)
    free(prefsFilePath);
}

bool NixPrefs::readPrefs(prefs_t *readTo)
{
  FILE *f = fopen(prefsFilePath, "r");
  if (!f)
    return false;

  if (fread(readTo, sizeof(prefs_t), 1, f) != 1) {
    fclose(f);
    return false;
  }

  fclose(f);
  if (readTo->magic != PREFSMAGIC) {
    return false;
  }
  if (readTo->prefsSize != sizeof(prefs_t)) {
    return false;
  }
  // The fields added since version 14 came out of the reserved space, so
  // the layout is the same. Whoever reads those fields has to check the
  // version first.
  if (readTo->version < 14 || readTo->version > PREFSVERSION) {
    return false;
  }

  return true;
}

bool NixPrefs::writePrefs(prefs_t *newPrefs)
{
  FILE *f = fopen(prefsFilePath, "w");
  if (!f)
    return false;

  if (fwrite(newPrefs, sizeof(prefs_t), 1, f) != 1) {
    fclose(f);
    return false;
  }

  fclose(f);
  return true;
}

// The IIgs's file is the //e's with "-gs" on the end, so a scratch
// instance's --prefs moves both

bool NixPrefs::readGSPrefs(gsprefs_t *readTo)
{
  FILE *f = fopen(path("-gs").c_str(), "r");
  if (!f)
    return false;
  memset(readTo, 0, sizeof(gsprefs_t));
  size_t got = fread(readTo, 1, sizeof(gsprefs_t), f);
  fclose(f);
  return gsPrefsValid(readTo, got);
}

bool NixPrefs::writeGSPrefs(gsprefs_t *newPrefs)
{
  newPrefs->magic = GSPREFSMAGIC;
  newPrefs->prefsSize = sizeof(gsprefs_t);
  newPrefs->version = GSPREFSVERSION;
  FILE *f = fopen(path("-gs").c_str(), "w");
  if (!f)
    return false;
  bool ok = fwrite(newPrefs, sizeof(gsprefs_t), 1, f) == 1;
  if (fclose(f) != 0)
    ok = false;
  return ok;
}
