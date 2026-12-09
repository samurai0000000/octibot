/*
 * OctiBotConfig.hxx
 *
 * Copyright (C) 2026, Charles Chiou
 */

#ifndef OCTIBOT_CONFIG_HXX
#define OCTIBOT_CONFIG_HXX

#include <cstdint>
#include <map>
#include <string>
#include <utility>
#include <vector>
#include "OctiBotEngine.hxx"

namespace octi {

class OctiBotConfigStore {
public:
    static std::string defaultConfigFilePath();
    static std::string defaultTokensFilePath();
    static std::string defaultConfigDir();
    static std::string expandUserPath(const std::string &path);

    bool loadFile(const std::string &path, std::string &errorOut);
    bool parseString(const std::string &content, std::string &errorOut);
    bool saveFile(const std::string &path, std::string &errorOut) const;

    bool loadTokensFile(const std::string &path, std::string &errorOut);

    std::vector<std::string> profileNames() const;
    bool hasProfile(const std::string &profileName) const;
    bool hasProfileKey(const std::string &profileName,
                       const std::string &key) const;
    OctiBotConfigStore resolveProfile(const std::string &profileName) const;
    const std::string &activeProfile() const { return _activeProfile; }
    void setActiveProfile(const std::string &profileName) { _activeProfile = profileName; }

    std::vector<std::pair<std::string, std::string>> tokenPool() const;
    std::string resolveTokenForRobot(const std::string &robotName) const;

    bool hasKey(const std::string &key) const;
    std::vector<std::string> keys() const;
    void set(const std::string &key, const std::string &value);

    std::string getString(const std::string &key,
                          const std::string &defaultVal = "") const;
    int getInt(const std::string &key, int defaultVal = 0) const;
    std::int64_t getInt64(const std::string &key,
                          std::int64_t defaultVal = 0) const;
    double getDouble(const std::string &key,
                     double defaultVal = 0.0) const;
    bool getBool(const std::string &key,
                 bool defaultVal = false) const;

    static int parseVerbosityLevel(const std::string &val, int defaultLevel = 3);
    int getVerbosityLevel(int defaultLevel = 3) const;
    static bool validateHostVariants(const std::string &val, std::string &errorOut);

    const std::map<std::string, std::string> &entries() const { return _entries; }
    const std::map<std::string, std::map<std::string, std::string>> &profiles() const { return _profiles; }
    void setProfileEntry(const std::string &profile, const std::string &key, const std::string &value) {
        _profiles[profile][key] = value;
    }

private:
    std::map<std::string, std::string> _entries;
    std::map<std::string, std::map<std::string, std::string>> _profiles;
    std::string _activeProfile;
};

void applyConfigToTuningProfile(const OctiBotConfigStore &config,
                               BotTuningProfile &profile);
void serializeTuningProfileToMap(const BotTuningProfile &profile,
                                 std::map<std::string, std::string> &out);

} // namespace octi

#endif /* OCTIBOT_CONFIG_HXX */

/*
 * Local variables:
 * mode: C++
 * c-file-style: "BSD"
 * c-basic-offset: 4
 * tab-width: 4
 * indent-tabs-mode: nil
 * End:
 */
