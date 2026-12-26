// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <algorithm>
#include <charconv>
#include <chrono>
#include <climits>
#include <cmath>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <future>
#include <locale>
#include <map>
#include <memory>
#include <sstream>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>
#include <sys/syscall.h>
#include <unistd.h>

#if __has_include(<linux/perf_event.h>)
#include <linux/perf_event.h>
#endif

#if __has_include(<drm/xe_drm.h>)
#include <fcntl.h>
#include <sys/ioctl.h>
#include <drm/xe_drm.h>
#endif

namespace IntelMetrics {
	namespace fs = std::filesystem;
	using std::string;
	using std::string_view;

	inline bool numbered(string_view name, string_view prefix) {
		return name.starts_with(prefix) and name.size() > prefix.size()
			and name.find_first_not_of("0123456789", prefix.size()) == name.npos;
	}

	// Entries under /proc can disappear between any two reads.
	template<class F>
	void each(const fs::path& path, F visit) {
		std::error_code ec;
		for (fs::directory_iterator it(path, ec), end; not ec and it != end; it.increment(ec))
			visit(it->path());
	}

	inline string text(const fs::path& path) {
		string s;
		std::ifstream(path) >> s;
		return s;
	}

	inline long long number(string_view s, int base = 10) {
		long long value;
		if (s.empty()) return -1;
		const auto end = s.data() + s.size();
		const auto [ptr, ec] = std::from_chars(s.data(), end, value, base);
		return ec == std::errc{} and ptr == end and value >= 0 ? value : -1;
	}

	inline long long now_us() {
		return std::chrono::duration_cast<std::chrono::microseconds>(
			std::chrono::steady_clock::now().time_since_epoch()).count();
	}

	// Busy microseconds / elapsed microseconds = fraction busy.
	// Energy microjoules / elapsed microseconds = watts.
	struct Counter {
		long long previous = -1, timestamp = 0;
		double rate(long long value, long long now) {
			double result = -1;
			if (previous >= 0 and value >= previous and now > timestamp)
				result = double(value - previous) / (now - timestamp);
			previous = value;
			timestamp = now;
			return result;
		}
	};

	struct PerfEnergy {
		int fd = -1;
		double joules = 0;
		uint64_t previous = 0;
		long long timestamp = -1;

		PerfEnergy() = default;
		PerfEnergy(const PerfEnergy&) = delete;
		PerfEnergy& operator=(const PerfEnergy&) = delete;
		~PerfEnergy() { if (fd >= 0) close(fd); }

		double watts(long long now) {
			uint64_t count;
			if (read(fd, &count, sizeof(count)) != sizeof(count)) {
				timestamp = -1;
				return -1;
			}
			double result = -1;
			if (timestamp >= 0 and now > timestamp and count >= previous)
				result = (count - previous) * joules * 1e6 / (now - timestamp);
			previous = count;
			timestamp = now;
			return std::isfinite(result) ? result : -1;
		}
	};

	struct Power {
		fs::path path; // Sysfs reading or PMU event descriptor; empty if unavailable.
		bool energy = false;
		Counter counter;
		std::unique_ptr<PerfEnergy> perf{};

		void discover(const fs::path& device) {
			each(device / "hwmon", [&](const fs::path& hwmon) {
				if (not path.empty()) return;
				// Prefer a device's card channel, then its package channel.
				for (const auto* name : {"power1_average", "power1_input", "energy1_input", "power2_average", "power2_input", "energy2_input"}) {
					const auto candidate = hwmon / name;
					std::error_code ec;
					if (not fs::is_regular_file(candidate, ec) or access(candidate.c_str(), R_OK) != 0) continue;
					path = candidate;
					energy = string_view(name).starts_with("energy");
					break;
				}
			});
		}

		void reset() {
			counter = {};
			if (perf) perf->timestamp = -1;
		}

		double watts(bool suspended = false) {
			if (perf) return perf->watts(now_us());
			if (path.empty()) return -1;
			if (suspended and path.filename() != "energy_uj") {
				reset();
				return -1;
			}
			const auto value = number(text(path));
			if (energy) return counter.rate(value, now_us());
			return value < 0 ? -1 : value / 1e6;
		}
	};

	inline int open_power_event(uint32_t type, unsigned config, int cpu) {
		#if defined(SYS_perf_event_open) && defined(PERF_FLAG_FD_CLOEXEC)
		perf_event_attr attr{};
		attr.size = sizeof(attr);
		attr.type = type;
		attr.config = config;
		return syscall(SYS_perf_event_open, &attr, -1, cpu, -1, PERF_FLAG_FD_CLOEXEC);
		#else
		(void)type; (void)config; (void)cpu;
		return -1;
		#endif
	}

	struct PowerPmu {
		fs::path root = "/sys/bus/event_source/devices/power";
		decltype(&open_power_event) open_event = open_power_event;

		Power energy(const string& name) const {
			// RAPL lists one representative CPU per package or die. A list
			// or range would give us a partial total or ambiguous GPU.
			const auto cpu = number(text(root / "cpumask"));
			if (cpu < 0 or cpu > INT_MAX) return {};
			const auto type = number(text(root / "type"));
			if (type <= 0 or type > UINT32_MAX or text(root / "format/event") != "config:0-7") return {};
			const auto path = root / "events" / name;
			const auto event = text(path);
			constexpr string_view prefix = "event=0x";
			if (not event.starts_with(prefix) or text(path.string() + ".unit") != "Joules") return {};
			const auto config = number(string_view(event).substr(prefix.size()), 16);
			if (config <= 0 or config > 255) return {};
			auto perf = std::make_unique<PerfEnergy>();
			std::istringstream scale(text(path.string() + ".scale"));
			scale.imbue(std::locale::classic());
			if (not (scale >> perf->joules) or not scale.eof() or not std::isfinite(perf->joules) or perf->joules <= 0)
				return {};
			perf->fd = open_event(type, config, cpu);
			if (perf->fd < 0) return {};
			return {path, true, {}, std::move(perf)};
		}
	};

	struct Npu {
		fs::path busy;
		Counter counter;
		Power power;

		void reset() {
			counter = {};
			power.reset();
		}

		int percent(long long now = now_us()) {
			const auto value = number(text(busy));
			const double ratio = counter.rate(value, now);
			return ratio < 0 ? -1 : std::lround(100 * std::min(ratio, 1.0));
		}
	};

	inline std::vector<Npu> npus(const fs::path& root = "/sys/class/accel") {
		std::vector<Npu> devices;
		each(root, [&](const fs::path& node) {
			if (not numbered(node.filename().string(), "accel")) return;
			const auto device = node / "device";
			std::error_code ec;
			if (fs::read_symlink(device / "driver", ec).filename() != "intel_vpu") return;
			auto busy = device / "npu_busy_time_us";
			if (number(text(busy)) < 0) return;
			auto& npu = devices.emplace_back();
			npu.busy = busy;
			npu.power.discover(device);
		});
		std::ranges::sort(devices, {}, &Npu::busy);
		return devices;
	}

	struct Ticks {
		long long busy = -1, total = -1, capacity = 1;
	};
	using Engines = std::map<string, Ticks>;
	using Clients = std::map<long long, Engines>;

	// The same DRM client may have descriptors in several processes.
	inline void read_client(std::istream& input, const string& pci, Clients& clients) {
		string driver, address;
		long long id = -1;
		Engines engines;
		for (string line; std::getline(input, line); ) {
			const auto colon = line.find(':');
			if (colon == string::npos or not line.starts_with("drm-")) continue;
			const auto start = line.find_first_not_of(" \t", colon + 1);
			if (start == string::npos) continue;
			const auto key = line.substr(0, colon);
			const auto value = line.substr(start);
			constexpr string_view cycles = "drm-cycles-", total = "drm-total-cycles-", capacity = "drm-engine-capacity-";
			if (key == "drm-driver") driver = value;
			else if (key == "drm-pdev") address = value;
			else if (key == "drm-client-id") id = number(value);
			else if (key.starts_with(cycles)) engines[key.substr(cycles.size())].busy = number(value);
			else if (key.starts_with(total)) engines[key.substr(total.size())].total = number(value);
			else if (key.starts_with(capacity)) engines[key.substr(capacity.size())].capacity = number(value);
		}
		if (driver == "xe" and address == pci and id >= 0 and not engines.empty())
			clients.try_emplace(id, std::move(engines));
	}

	inline int utilization(const Clients& previous, const Clients& current) {
		std::map<string, double> totals;
		for (const auto& [id, engines] : current) {
			auto client = previous.find(id);
			if (client == previous.end()) continue;
			for (const auto& [name, ticks] : engines) {
				auto it = client->second.find(name);
				if (it == client->second.end()) continue;
				const auto& old = it->second;
				if (old.busy < 0 or old.total < 0 or ticks.total <= old.total or ticks.busy < old.busy
					or ticks.capacity <= 0 or ticks.capacity != old.capacity) continue;
				totals[name] += double(ticks.busy - old.busy) / (ticks.total - old.total) / ticks.capacity;
			}
		}
		double peak = -1;
		for (const auto& [_, ratio] : totals) peak = std::max(peak, ratio);
		return peak < 0 ? -1 : std::lround(100 * std::min(peak, 1.0));
	}

	struct DeviceFd {
		int fd;
		explicit DeviceFd(int fd) : fd(fd) {}
		DeviceFd(const DeviceFd&) = delete;
		DeviceFd& operator=(const DeviceFd&) = delete;
		~DeviceFd() { if (fd >= 0) close(fd); }
	};

	// Both Xe queries return a header followed by a variable-length array.
	#if defined(DRM_IOCTL_XE_DEVICE_QUERY)
	inline std::vector<uint64_t> xe_query(const std::vector<fs::path>& nodes, uint32_t id) {
		for (const auto& node : nodes) {
			if (not numbered(node.filename().string(), "renderD")) continue;
			drm_xe_device_query query{};
			query.query = id;
			const DeviceFd file(open(node.c_str(), O_RDONLY | O_CLOEXEC | O_NOFOLLOW));
			if (file.fd < 0) continue;
			const bool valid = ioctl(file.fd, DRM_IOCTL_XE_DEVICE_QUERY, &query) == 0
				and query.size > 0 and query.size <= 1024 * 1024 and query.size % sizeof(uint64_t) == 0;
			if (not valid) continue;
			std::vector<uint64_t> data(query.size / sizeof(uint64_t));
			query.data = reinterpret_cast<uintptr_t>(data.data());
			const bool ok = ioctl(file.fd, DRM_IOCTL_XE_DEVICE_QUERY, &query) == 0;
			if (ok and query.size == data.size() * sizeof(uint64_t)) return data;
		}
		return {};
	}
	#endif

	struct XePmu {
		uint32_t type = 0;
		int cpu = -1;
		uint64_t active = 0, total = 0;
		std::vector<uint64_t> engines;

		static XePmu discover(const fs::path& device, const fs::path& root = "/sys/bus/event_source/devices") {
			auto name = "xe_" + device.filename().string();
			std::ranges::replace(name, ':', '_');
			const auto dir = root / name;
			const auto type = number(text(dir / "type")), cpu = number(text(dir / "cpumask"));
			if (type <= 0 or type > UINT32_MAX or cpu < 0 or cpu > INT_MAX
				or text(dir / "format/event") != "config:0-11"
				or text(dir / "format/engine_instance") != "config:12-19"
				or text(dir / "format/engine_class") != "config:20-27"
				or text(dir / "format/gt") != "config:60-63") return {};
			const auto event = [&](const char* file) {
				const auto s = text(dir / "events" / file);
				return s.starts_with("event=0x") ? number(string_view(s).substr(8), 16) : -1;
			};
			const auto busy = event("engine-active-ticks"), ticks = event("engine-total-ticks");
			if (busy <= 0 or busy > 4095 or ticks <= 0 or ticks > 4095 or busy == ticks) return {};
			return {uint32_t(type), int(cpu), uint64_t(busy), uint64_t(ticks), {}};
		}

		#if defined(DRM_IOCTL_XE_DEVICE_QUERY) && defined(DRM_XE_DEVICE_QUERY_ENGINES)
		bool decode_engines(const std::vector<uint64_t>& data) {
			const auto size = data.size() * sizeof(uint64_t);
			if (size < sizeof(drm_xe_query_engines)) return false;
			const auto* info = reinterpret_cast<const drm_xe_query_engines*>(data.data());
			if (size != sizeof(*info) + uint64_t(info->num_engines) * sizeof(drm_xe_engine)) return false;
			std::vector<uint64_t> ids;
			for (uint32_t i = 0; i < info->num_engines; ++i) {
				const auto e = info->engines[i].instance;
				if (e.engine_class == DRM_XE_ENGINE_CLASS_VM_BIND) continue;
				if (e.gt_id > 15 or e.engine_class > 255 or e.engine_instance > 255) return false;
				ids.push_back((uint64_t(e.gt_id) << 60) | (uint64_t(e.engine_class) << 20)
					| (uint64_t(e.engine_instance) << 12));
			}
			engines = std::move(ids);
			return not engines.empty();
		}
		#endif

		bool query_engines(const std::vector<fs::path>& nodes) {
			#if defined(DRM_IOCTL_XE_DEVICE_QUERY) && defined(DRM_XE_DEVICE_QUERY_ENGINES)
			return decode_engines(xe_query(nodes, DRM_XE_DEVICE_QUERY_ENGINES));
			#else
			(void)nodes;
			return false;
			#endif
		}

		static int open_event(uint32_t type, uint64_t config, int cpu, int leader) {
			#if defined(SYS_perf_event_open) && defined(PERF_FLAG_FD_CLOEXEC)
			perf_event_attr attr{};
			attr.size = sizeof(attr);
			attr.type = type;
			attr.config = config;
			attr.read_format = PERF_FORMAT_GROUP;
			return syscall(SYS_perf_event_open, &attr, -1, cpu, leader, PERF_FLAG_FD_CLOEXEC);
			#else
			(void)type; (void)config; (void)cpu; (void)leader;
			return -1;
			#endif
		}

		// Read both counters together and subtract a common baseline, since
		// the leader starts counting before its sibling is attached.
		struct Pair {
			DeviceFd leader{-1}, sibling{-1};
			struct Counts { uint64_t nr, busy, ticks; } start{};

			bool read_counts(Counts& counts) const {
				return read(leader.fd, &counts, sizeof(counts)) == sizeof(counts) and counts.nr == 2;
			}
			double usage() const {
				Counts end{};
				if (not read_counts(end) or end.ticks <= start.ticks or end.busy < start.busy) return -1;
				return double(end.busy - start.busy) / (end.ticks - start.ticks);
			}
		};

		struct Sample { int percent = -1; long long finished = 0; };
		std::future<Sample> sample(decltype(&open_event) open = open_event) const {
			if (engines.empty()) return {};
			std::vector<Pair> pairs(engines.size());
			for (size_t i = 0; i < engines.size(); ++i) {
				auto& p = pairs[i];
				p.leader.fd = open(type, engines[i] | active, cpu, -1);
				if (p.leader.fd < 0) return {};
				p.sibling.fd = open(type, engines[i] | total, cpu, p.leader.fd);
				if (p.sibling.fd < 0 or not p.read_counts(p.start)) return {};
			}
			// Xe holds a force-wake reference for the lifetime of each event.
			// Close them in the worker, even if the UI is paused or hidden.
			try {
				return std::async(std::launch::async, [pairs = std::move(pairs)]() mutable {
					std::this_thread::sleep_for(std::chrono::milliseconds(50));
					auto counters = std::move(pairs);
					double peak = 0;
					for (const auto& p : counters) {
						const auto ratio = p.usage();
						if (ratio < 0) return Sample{};
						peak = std::max(peak, ratio);
					}
					counters.clear();
					return Sample{int(std::lround(100 * std::min(peak, 1.0))), now_us()};
				});
			} catch (const std::system_error&) {
				return {};
			}
		}
	};

	struct Xe {
		fs::path device;
		std::vector<fs::path> nodes;
		Power power;
		Clients previous, current;
		bool enabled = true, suspended = false;
		XePmu pmu;
		std::future<XePmu::Sample> pending;
		XePmu::Sample last;
		Power rapl_candidate;
		bool deferred = false;
		double last_watts = -1;

		// All three paths (perf, fdinfo and hwmon) can restart the driver's
		// autosuspend timer. Give an idle device time to suspend between reads.
		bool begin_scan() {
			current.clear();
			const auto power_dir = device / "power";
			const auto status = text(power_dir / "runtime_status");
			suspended = status == "suspended";
			deferred = false;
			if (pending.valid()) {
				if (pending.wait_for(std::chrono::seconds(0)) != std::future_status::ready) {
					deferred = true;
					return false;
				}
				last = pending.get();
				if (last.percent < 0) pmu = {};
			}
			if (status != "active") {
				previous.clear();
				last = {};
				deferred = true;
				return false;
			}
			if (last.finished and number(text(power_dir / "runtime_usage")) <= 0
				and text(power_dir / "control") == "auto") {
				// Linux allows the autosuspend timer 25% slack. Also allow
				// for deferred release of the driver's runtime PM references.
				const auto delay = number(text(power_dir / "autosuspend_delay_ms"));
				const auto delay_ms = delay < 0 or delay > INT_MAX ? 1000 : delay;
				deferred = now_us() - last.finished < delay_ms * 1250 + 500'000;
			}
			return not deferred;
		}

		// Package energy does not wake the GPU. Device-local hwmon can.
		double watts(bool refresh) {
			if (power.perf or power.path.filename() == "energy_uj") return power.watts();
			if (power.path.empty()) return -1;
			if (suspended) {
				power.reset();
				last_watts = -1;
			} else if (refresh and not deferred) {
				last_watts = power.watts();
				last.finished = now_us();
			}
			return last_watts;
		}

		void reset() {
			pending = {};
			last = {};
			previous.clear();
			current.clear();
			power.reset();
			last_watts = -1;
		}

		int percent() {
			if (suspended) return 0;
			if (pmu.type or deferred) return last.percent;
			last = {utilization(previous, current), now_us()};
			previous = std::move(current);
			current.clear();
			return last.percent;
		}
	};

	// Locate a package by the kernel's domain name; indexes also cover psys.
	inline std::vector<fs::path> packages(const fs::path& root) {
		std::vector<fs::path> result;
		each(root, [&](const fs::path& zone) {
			if (numbered(zone.filename().string(), "intel-rapl:") and numbered(text(zone / "name"), "package-"))
				result.push_back(zone);
		});
		return result;
	}

	inline std::vector<Power> package_sensors(const fs::path& root = "/sys/class/powercap", const PowerPmu& pmu = {}) {
		std::vector<Power> sensors;
		const auto zones = packages(root);
		for (const auto& zone : zones) {
			const auto path = zone / "energy_uj";
			if (number(text(path)) < 0) {
				if (zones.size() > 1) return {}; // Don't sum an incomplete set.
				break;
			}
			sensors.push_back({path, true, {}});
		}
		if (sensors.empty()) {
			auto sensor = pmu.energy("energy-pkg");
			if (not sensor.path.empty()) sensors.push_back(std::move(sensor));
		}
		return sensors;
	}

	// Intel PP1 ("uncore" in powercap, "energy-gpu" in perf) is a package
	// domain. Never charge it to a discrete card or guess between packages.
	inline fs::path graphics_energy(const std::vector<fs::path>& zones) {
		fs::path result;
		if (zones.size() != 1) return {};
		each(zones.front(), [&](const fs::path& child) {
			if (child.filename().string().starts_with("intel-rapl:") and text(child / "name") == "uncore"
				and number(text(child / "energy_uj")) >= 0)
				result = child / "energy_uj";
		});
		return result;
	}

	inline fs::path graphics_energy(const fs::path& root) {
		return graphics_energy(packages(root));
	}

	inline Power graphics_power(const fs::path& root, const PowerPmu& pmu = {}) {
		const auto zones = packages(root);
		if (zones.size() > 1) return {};
		const auto path = graphics_energy(zones);
		if (not path.empty()) return {path, true, {}};
		return pmu.energy("energy-gpu");
	}

	// Optional UAPI: older build hosts can still use hwmon and DRM fdinfo.
	#if defined(DRM_IOCTL_XE_DEVICE_QUERY) && defined(DRM_XE_QUERY_CONFIG_FLAG_HAS_VRAM)
	inline bool integrated(const Xe& xe) {
		const auto data = xe_query(xe.nodes, DRM_XE_DEVICE_QUERY_CONFIG);
		if (data.size() * sizeof(uint64_t) < sizeof(drm_xe_query_config) + (DRM_XE_QUERY_CONFIG_FLAGS + 1) * sizeof(__u64))
			return false;
		const auto* config = reinterpret_cast<const drm_xe_query_config*>(data.data());
		return config->num_params > DRM_XE_QUERY_CONFIG_FLAGS
			and not (config->info[DRM_XE_QUERY_CONFIG_FLAGS] & DRM_XE_QUERY_CONFIG_FLAG_HAS_VRAM);
	}
	#endif

	inline std::vector<fs::path> drm_devices(const fs::path& root, string_view driver) {
		std::vector<fs::path> devices;
		each(root, [&](const fs::path& card) {
			if (not numbered(card.filename().string(), "card")) return;
			std::error_code ec;
			const auto device = fs::canonical(card / "device", ec);
			if (not ec and fs::read_symlink(device / "driver", ec).filename() == driver)
				devices.push_back(device);
		});
		std::ranges::sort(devices);
		return devices;
	}

	inline std::vector<Xe> cards(const fs::path& root = "/sys/class/drm", const fs::path& powercap = "/sys/class/powercap",
		const fs::path& pmus = "/sys/bus/event_source/devices", const fs::path& dri = "/dev/dri") {
		std::vector<Xe> devices;
		for (const auto& device : drm_devices(root, "xe")) {
			auto& xe = devices.emplace_back();
			xe.device = device;
			#if defined(DRM_IOCTL_XE_DEVICE_QUERY) && defined(DRM_XE_DEVICE_QUERY_ENGINES)
			xe.pmu = XePmu::discover(device, pmus);
			#else
			(void)pmus;
			#endif
			each(device / "drm", [&](const fs::path& node) {
				const auto name = node.filename().string();
				if (numbered(name, "card") or numbered(name, "renderD"))
					xe.nodes.emplace_back(dri / name);
			});
			xe.power.discover(device);
		}
		#if defined(DRM_IOCTL_XE_DEVICE_QUERY) && defined(DRM_XE_QUERY_CONFIG_FLAG_HAS_VRAM)
		if (devices.size() == 1 and devices.front().power.path.empty() and drm_devices(root, "i915").empty()) {
			devices.front().rapl_candidate = graphics_power(powercap, PowerPmu{pmus / "power"});
		}
		#else
		(void)powercap;
		#endif
		return devices;
	}

	// Scan once for all cards. Skip suspended devices since the Xe fdinfo
	// callback takes a runtime power reference.
	inline void scan(std::vector<Xe>& devices, const fs::path& proc = "/proc") {
		std::map<fs::path, Xe*> active;
		for (auto& xe : devices) {
			if (not xe.enabled or not xe.begin_scan()) continue;
			#if defined(DRM_IOCTL_XE_DEVICE_QUERY) && defined(DRM_XE_QUERY_CONFIG_FLAG_HAS_VRAM)
			// Even opening a render node can resume a suspended GPU.
			if (not xe.rapl_candidate.path.empty()) {
				if (integrated(xe)) xe.power = std::move(xe.rapl_candidate);
				xe.rapl_candidate = {};
			}
			#endif
			if (xe.pmu.type) {
				if (not xe.pmu.engines.empty() or xe.pmu.query_engines(xe.nodes))
					xe.pending = xe.pmu.sample();
				if (xe.pending.valid()) continue;
				xe.pmu = {}; // No partial engine totals. Fall back on this card only.
			}
			for (const auto& node : xe.nodes) active.emplace(node, &xe);
		}
		if (active.empty()) return;
		each(proc, [&](const fs::path& process) {
			if (not numbered(process.filename().string(), "")) return;
			each(process / "fd", [&](const fs::path& fd) {
				std::error_code ec;
				const auto target = fs::read_symlink(fd, ec);
				if (ec) return;
				const auto it = active.find(target);
				if (it == active.end()) return;
				auto& xe = *it->second;
				std::ifstream file(process / "fdinfo" / fd.filename());
				read_client(file, xe.device.filename().string(), xe.current);
			});
		});
	}
}
