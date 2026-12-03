/*
 * OctiCore.cxx
 *
 * Copyright (C) 2026, Charles Chiou
 */

#include "OctiCore.hxx"
#include "Version.hxx"
#include <sstream>

namespace octi {

OctiCore::OctiCore()
{
}

OctiCore::~OctiCore()
{
}

const char *OctiCore::versionString()
{
    return OCTI_VERSION_STRING;
}

std::string OctiCore::buildBanner(const char *componentName)
{
    const char *name = (componentName != nullptr && componentName[0] != '\0')
        ? componentName : "octi";
    std::ostringstream oss;
    oss << name << " version " << OCTI_VERSION_STRING << "\n"
        << "Built: " << OCTI_WHOAMI << "@" << OCTI_HOSTNAME
        << " " << OCTI_DATE << "\n";
    return oss.str();
}

std::string OctiCore::buildVersionInfo(const char *programName)
{
    const char *name = (programName != nullptr && programName[0] != '\0')
        ? programName : "octibot";
    const std::string ver(OCTI_VERSION_STRING);
    const std::string date(OCTI_DATE);
    const std::string whoami(OCTI_WHOAMI);
    const std::string host(OCTI_HOSTNAME);

    std::ostringstream oss;
    oss << name << " " << ver;

    std::ostringstream meta;
    if (!date.empty()) {
        meta << "compiled " << date;
    }
    if (!whoami.empty()) {
        if (meta.tellp() > 0) {
            meta << " ";
        } else {
            meta << "compiled ";
        }
        meta << "by " << whoami;
    }
    if (!host.empty()) {
        if (meta.tellp() > 0) {
            meta << " ";
        } else {
            meta << "compiled ";
        }
        meta << "on " << host;
    }
    const std::string metaStr = meta.str();
    if (!metaStr.empty()) {
        oss << " (" << metaStr << ")";
    }
    return oss.str();
}

} // namespace octi

/*
 * Local variables:
 * mode: C++
 * c-file-style: "BSD"
 * c-basic-offset: 4
 * tab-width: 4
 * indent-tabs-mode: nil
 * End:
 */
