#include "HardwareConfig.h"

#include "JsonFile.h"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <cmath>
#include <fstream>
#include <limits>

namespace hqcore {

namespace {

bool validMicrostepping(const Microstepping &value) {
	const auto supported = [](int division) {
		return std::ranges::find(kMicrostepDivisions, division) != kMicrostepDivisions.end();
	};
	return (value.measured == 0 && value.reference == 0) ||
	       (supported(value.measured) && supported(value.reference));
}

std::optional<Microstepping> readMicrostepping(const nlohmann::json &root, const std::string &key) {
	if (!root.contains(key) || !root[key].is_object())
		return Microstepping{};
	const auto &motor = root[key];
	if (!motor.contains("microstepping") && !motor.contains("profileMicrostepping"))
		return Microstepping{};
	try {
		if (!motor.at("microstepping").is_number_integer() ||
		    !motor.at("profileMicrostepping").is_number_integer())
			return std::nullopt;
		const Microstepping value{motor.at("microstepping").get<int>(),
					  motor.at("profileMicrostepping").get<int>()};
		if (validMicrostepping(value))
			return value;
	} catch (const nlohmann::json::exception &) {
	}
	return std::nullopt;
}

std::optional<MotorConfig> parseMotor(const nlohmann::json &root,
				       const std::string &key) {
	if (!root.contains(key) || !root[key].is_object())
		return std::nullopt;
	const auto &j = root[key];

	MotorConfig cfg;
	cfg.name = key;
	if (!j.contains("pinEnable") || !j.contains("pinDirection") ||
	    !j.contains("pinStep") || !j.contains("minSpeed") ||
	    !j.contains("maxSpeed") || !j.contains("stopPin") ||
	    !j.contains("stopState")) {
		return std::nullopt;
	}

	try {
		cfg.pinEnable = j.at("pinEnable").get<int>();
		cfg.pinDirection = j.at("pinDirection").get<int>();
		cfg.pinStep = j.at("pinStep").get<int>();
		cfg.invert = j.value("invert", false);
		cfg.minSpeed = j.at("minSpeed").get<double>();
		cfg.maxSpeed = j.at("maxSpeed").get<double>();
		cfg.stopPin = j.at("stopPin").get<int>();
		cfg.stopState = j.at("stopState").get<int>();
		if (j.contains("learnPin"))
			cfg.learnPin = j.at("learnPin").get<int>();
	} catch (const nlohmann::json::exception &) {
		return std::nullopt;
	}

	const auto microstepping = readMicrostepping(root, key);
	if (!microstepping || cfg.minSpeed <= 0.0 || cfg.maxSpeed < cfg.minSpeed ||
	    (cfg.learnPin && *cfg.learnPin < 0))
		return std::nullopt;
	cfg.microstepping = *microstepping;
	cfg.minSpeed *= microstepping->scale();
	cfg.maxSpeed *= microstepping->scale();
	if (cfg.minSpeed <= 0.0 || !std::isfinite(cfg.maxSpeed))
		return std::nullopt;

	if (j.contains("flags") && j["flags"].is_array()) {
		for (const auto &flag : j["flags"]) {
			if (flag == "pullUp")
				cfg.pullUp = true;
			else if (flag == "pullDown")
				cfg.pullDown = true;
		}
	}

	return cfg;
}

std::optional<FilmFormatMotorConfig> parseFilmFormatMotor(const nlohmann::json &root,
							    const std::string &key, double scale) {
	if (!root.contains(key) || !root[key].is_object())
		return std::nullopt;
	const auto &j = root[key];

	if (!j.contains("speed") || !j.contains("speed2") || !j.contains("targetTime") ||
	    !j.contains("ignoreInitial") || !j.contains("faultTreshold")) {
		return std::nullopt;
	}

	FilmFormatMotorConfig cfg;
	try {
		cfg.speed = j.at("speed").get<double>();
		cfg.speed2 = j.at("speed2").get<double>();
		cfg.targetTime = j.at("targetTime").get<double>();
		cfg.ignoreInitial = j.at("ignoreInitial").get<long>();
		cfg.sensorIgnoreInitial = j.value("sensorIgnoreInitial", cfg.ignoreInitial);
		cfg.faultTreshold = j.at("faultTreshold").get<long>();
		cfg.calibrateSensor = j.value("calibrateSensor", false);
	} catch (const nlohmann::json::exception &) {
		return std::nullopt;
	}

	if (cfg.speed <= 0.0 || cfg.speed2 <= 0.0 || cfg.targetTime <= 0.0 ||
	    cfg.ignoreInitial < 0 || cfg.faultTreshold <= 0 ||
	    cfg.sensorIgnoreInitial < cfg.ignoreInitial ||
	    (cfg.calibrateSensor && cfg.ignoreInitial == 0) ||
	    cfg.sensorIgnoreInitial - cfg.ignoreInitial > cfg.faultTreshold) {
		return std::nullopt;
	}
	if (scale == 1.0)
		return cfg;

	const auto scaledCount = [scale](long count) -> std::optional<long> {
		const long double rounded = std::round(static_cast<long double>(count) * scale);
		if (rounded >= static_cast<long double>(std::numeric_limits<long>::max()))
			return std::nullopt;
		return count == 0 ? 0 : std::max(1L, static_cast<long>(rounded));
	};
	const auto initial = scaledCount(cfg.ignoreInitial);
	const auto sensorDelay = scaledCount(cfg.sensorIgnoreInitial - cfg.ignoreInitial);
	const auto threshold = scaledCount(cfg.faultTreshold);
	if (!initial || !sensorDelay || !threshold ||
	    *sensorDelay > std::numeric_limits<long>::max() - *initial)
		return std::nullopt;
	cfg.ignoreInitial = *initial;
	cfg.sensorIgnoreInitial = *initial + *sensorDelay;
	cfg.faultTreshold = *threshold;
	cfg.speed *= scale;
	cfg.speed2 *= scale;
	if (!std::isfinite(cfg.speed) || !std::isfinite(cfg.speed2))
		return std::nullopt;

	return cfg;
}

} // namespace

std::optional<HardwareConfig> HardwareConfig::load(const std::string &path) {
	std::ifstream in(path);
	if (!in)
		return std::nullopt;

	nlohmann::json root;
	try {
		in >> root;
	} catch (const nlohmann::json::exception &) {
		return std::nullopt;
	}
	if (!root.is_object())
		return std::nullopt;

	auto feeder = parseMotor(root, "feeder");
	auto filmdrive = parseMotor(root, "filmdrive");
	auto pickup = parseMotor(root, "pickup");
	if (!feeder || !filmdrive || !pickup)
		return std::nullopt;

	HardwareConfig cfg;
	cfg.feeder = std::move(*feeder);
	cfg.filmdrive = std::move(*filmdrive);
	cfg.pickup = std::move(*pickup);
	return cfg;
}

std::optional<FilmFormatConfig> HardwareConfig::loadFilmFormat(const std::string &path,
								 const std::string &formatName) {
	std::ifstream in(path);
	if (!in)
		return std::nullopt;

	nlohmann::json root;
	try {
		in >> root;
	} catch (const nlohmann::json::exception &) {
		return std::nullopt;
	}
	if (!root.is_object() || !root.contains("filmFormats") ||
	    !root["filmFormats"].is_object()) {
		return std::nullopt;
	}
	const auto &formats = root["filmFormats"];
	if (!formats.contains(formatName) || !formats[formatName].is_object())
		return std::nullopt;
	const auto &format = formats[formatName];

	const auto feederCalibration = readMicrostepping(root, "feeder");
	const auto filmdriveCalibration = readMicrostepping(root, "filmdrive");
	const auto pickupCalibration = readMicrostepping(root, "pickup");
	if (!feederCalibration || !filmdriveCalibration || !pickupCalibration)
		return std::nullopt;
	auto feeder = parseFilmFormatMotor(format, "feeder", feederCalibration->scale());
	auto filmdrive = parseFilmFormatMotor(format, "filmdrive", filmdriveCalibration->scale());
	auto pickup = parseFilmFormatMotor(format, "pickup", pickupCalibration->scale());
	if (!feeder || !filmdrive || !pickup)
		return std::nullopt;

	FilmFormatConfig cfg;
	cfg.feeder = *feeder;
	cfg.filmdrive = *filmdrive;
	cfg.pickup = *pickup;
	return cfg;
}

std::optional<std::vector<std::string>>
HardwareConfig::listFilmFormatNames(const std::string &path) {
	std::ifstream in(path);
	if (!in)
		return std::nullopt;

	nlohmann::json root;
	try {
		in >> root;
	} catch (const nlohmann::json::exception &) {
		return std::nullopt;
	}
	if (!root.is_object() || !root.contains("filmFormats") ||
	    !root["filmFormats"].is_object()) {
		return std::nullopt;
	}

	std::vector<std::string> names;
	for (auto it = root["filmFormats"].begin(); it != root["filmFormats"].end(); ++it)
		names.push_back(it.key());
	return names;
}

bool HardwareConfig::saveMotorSettings(const std::string &path, const std::array<bool, 3> &inverts,
				       const std::array<Microstepping, 3> &microstepping) {
	nlohmann::ordered_json root;
	if (!readJsonObject(path, root))
		return false;
	constexpr std::array keys{"feeder", "filmdrive", "pickup"};
	for (std::size_t i = 0; i < keys.size(); ++i) {
		const auto key = keys[i];
		const auto calibration = microstepping[i];
		if (!root.contains(key) || !root[key].is_object() || !validMicrostepping(calibration))
			return false;
		auto &motor = root[key];
		motor["invert"] = inverts[i];
		if (calibration.measured) {
			motor["microstepping"] = calibration.measured;
			motor["profileMicrostepping"] = calibration.reference;
		}
	}
	return writeJsonAtomic(path, root);
}

} // namespace hqcore
