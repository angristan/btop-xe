// SPDX-License-Identifier: Apache-2.0
// Standalone Linux test: compile as C++23 with assertions enabled.
#include "../src/linux/intel_metrics.hpp"
#include <cassert>
#include <cstdlib>
#include <fcntl.h>

using namespace IntelMetrics;

static void put(const fs::path& path, const string& value) {
	fs::create_directories(path.parent_path());
	std::ofstream out(path);
	out << value << '\n';
	assert(out);
}

static string client(string pci, int id, int busy, int total) {
	return "drm-driver:\txe\ndrm-pdev:\t" + pci + "\ndrm-client-id:\t" + std::to_string(id)
		+ "\ndrm-cycles-vcs:\t" + std::to_string(busy) + "\ndrm-total-cycles-vcs:\t" + std::to_string(total)
		+ "\ndrm-engine-capacity-vcs:\t2\ndrm-cycles-rcs:\t0\ndrm-total-cycles-rcs:\t" + std::to_string(total);
}

static void test_power_pmu(const fs::path& root) {
	const auto dir = root / "power", cap = root / "cap";
	const auto package = cap / "intel-rapl:3", gpu = package / "intel-rapl:3:0";
	put(package / "name", "package-1");
	put(gpu / "name", "uncore");
	put(dir / "type", "17");
	put(dir / "cpumask", "6");
	put(dir / "format/event", "config:0-7");
	put(dir / "events/energy-pkg", "event=0x02");
	put(dir / "events/energy-gpu", "event=0x04");
	for (const auto* event : {"energy-pkg", "energy-gpu"}) {
		const auto path = (dir / "events" / event).string();
		put(path + ".unit", "Joules");
		put(path + ".scale", "2.3283064365386962890625e-10");
	}

	// A pipe supplies native u64 perf reads without touching the host PMU.
	static int fds[2];
	if (pipe(fds) != 0) std::abort();
	static unsigned opened;
	PowerPmu pmu{dir, [](uint32_t type, unsigned config, int cpu) {
		assert(type == 17 and cpu == 6);
		opened = config;
		return dup(fds[0]);
	}};
	auto sensors = package_sensors(cap, pmu);
	assert(sensors.size() == 1 and opened == 2);
	assert(sensors.front().path == dir / "events/energy-pkg");
	auto power = std::move(sensors.front());
	sensors.clear();
	const auto fd = power.perf->fd;
	const uint64_t joule = uint64_t{1} << 32;
	const uint64_t counts[] = {joule, 3 * joule, 3 * joule, 0};
	if (write(fds[1], counts, sizeof(counts)) != sizeof(counts)) std::abort();
	assert(power.perf->watts(100) < 0);
	assert(power.perf->watts(500'100) == 4);
	assert(power.perf->watts(600'100) == 0);
	assert(power.perf->watts(700'100) < 0);
	power = graphics_power(cap, pmu);
	assert(fcntl(fd, F_GETFD) == -1);
	assert(opened == 4 and power.path == dir / "events/energy-gpu");
	if (write(fds[1], counts, sizeof(joule)) != sizeof(joule)) std::abort();
	assert(power.watts(true) < 0 and power.perf->previous == joule);
	power.reset();
	assert(power.perf->timestamp == -1);
	close(fds[1]);
	assert(power.watts() < 0); // EOF
	close(fds[0]);

	pmu.open_event = [](uint32_t, unsigned, int) { return -1; };
	assert(package_sensors(cap, pmu).empty() and graphics_power(cap, pmu).path.empty());
	pmu.open_event = [](uint32_t, unsigned, int) -> int { std::abort(); };
	put(package / "energy_uj", "1000");
	put(gpu / "energy_uj", "100");
	assert(package_sensors(cap, pmu).front().path == package / "energy_uj");
	assert(graphics_power(cap, pmu).path == gpu / "energy_uj");
	put(cap / "intel-rapl:5/name", "package-2");
	assert(package_sensors(cap, pmu).empty() and graphics_power(cap, pmu).path.empty());
	fs::remove_all(cap);
	for (const auto* mask : {"", "0,6", "0-2", "7x"}) {
		put(dir / "cpumask", mask);
		assert(package_sensors(cap, pmu).empty() and graphics_power(cap, pmu).path.empty());
	}
	put(dir / "cpumask", "6");
	put(dir / "events/energy-pkg", "event=0x02,extra=1");
	assert(package_sensors(cap, pmu).empty());
	put(dir / "events/energy-pkg", "event=0x02");
	put(dir / "events/energy-pkg.unit", "Watts");
	assert(package_sensors(cap, pmu).empty());
	for (const auto* scale : {"0", "-1", "nan", "1.5x"}) {
		put(dir / "events/energy-gpu.scale", scale);
		assert(graphics_power(cap, pmu).path.empty());
	}
}

static void test_xe_pmu(const fs::path& root) {
	const auto device = root / "0004:03:02.1";
	const auto dir = root / "xe_0004_03_02.1";
	put(dir / "type", "38");
	put(dir / "cpumask", "7");
	put(dir / "format/event", "config:0-11");
	put(dir / "format/gt", "config:60-63");
	put(dir / "format/engine_class", "config:20-27");
	put(dir / "format/engine_instance", "config:12-19");
	put(dir / "events/engine-active-ticks", "event=0x09");
	assert(not XePmu::discover(device, root).type);
	put(dir / "events/engine-total-ticks", "event=0x0a");
	auto pmu = XePmu::discover(device, root);
	assert(pmu.type == 38 and pmu.cpu == 7 and pmu.active == 9 and pmu.total == 10);
	put(dir / "format/gt", "config:56-59");
	assert(not XePmu::discover(device, root).type);
	put(dir / "format/gt", "config:60-63");
	put(dir / "events/engine-active-ticks", "event=0x09,other=1");
	assert(not XePmu::discover(device, root).type);

	// Replay group reads for two engines. A second GT and nonzero instance
	// exercise all fields, including the upper 32 bits of perf's config.
	constexpr uint64_t video = (uint64_t{1} << 60) | (2 << 20) | (3 << 12);
	#if defined(DRM_IOCTL_XE_DEVICE_QUERY) && defined(DRM_XE_DEVICE_QUERY_ENGINES)
	std::vector<uint64_t> data((sizeof(drm_xe_query_engines) + 3 * sizeof(drm_xe_engine)) / sizeof(uint64_t));
	auto* info = reinterpret_cast<drm_xe_query_engines*>(data.data());
	info->num_engines = 4;
	assert(not pmu.decode_engines(data));
	info->num_engines = 3;
	info->engines[1].instance = {DRM_XE_ENGINE_CLASS_VIDEO_DECODE, 3, 16, 0};
	assert(not pmu.decode_engines(data) and pmu.engines.empty());
	info->engines[1].instance.gt_id = 1;
	info->engines[2].instance.engine_class = DRM_XE_ENGINE_CLASS_VM_BIND;
	assert(pmu.decode_engines(data) and pmu.engines == std::vector<uint64_t>({0, video}));
	#else
	pmu.engines = {0, video};
	#endif
	static std::vector<int> opened;
	static uint64_t second_total = 600;
	auto open = [](uint32_t type, uint64_t config, int cpu, int leader) {
		assert(type == 38 and cpu == 7);
		const bool second = opened.size() >= 2;
		assert(config == ((second ? video : 0) | (leader < 0 ? 9 : 10)));
		int fd;
		if (leader < 0) {
			int fds[2];
			if (pipe(fds) != 0) std::abort();
			const uint64_t counts[] = {2, 20, 500, 2, second ? 92u : 22u, second ? second_total : 600};
			if (write(fds[1], counts, sizeof(counts)) != sizeof(counts)) std::abort();
			close(fds[1]);
			fd = fds[0];
		} else {
			assert(leader == opened.back());
			fd = dup(leader);
		}
		opened.push_back(fd);
		return fd;
	};
	auto closed = [] {
		for (int fd : opened) assert(fcntl(fd, F_GETFD) == -1);
		opened.clear();
	};
	std::vector<Xe> devices(1);
	auto& xe = devices.front();
	xe.device = device;
	xe.pmu = pmu;
	put(device / "power/runtime_status", "suspended");
	xe.rapl_candidate.path = root / "energy_uj";
	scan(devices, root);
	assert(xe.power.path.empty() and not xe.rapl_candidate.path.empty());
	xe.rapl_candidate = {};
	assert(xe.pmu.type and not xe.pending.valid() and xe.percent() == 0);
	put(device / "power/runtime_status", "active");
	put(device / "power/runtime_usage", "0");
	put(device / "power/control", "auto");
	put(device / "power/autosuspend_delay_ms", "1000");
	xe.pending = pmu.sample(open);
	assert(xe.pending.valid());
	xe.pending.wait();
	closed(); // The worker must release every counter before the next refresh.
	scan(devices, root);
	assert(xe.percent() == 72 and not xe.pending.valid() and xe.current.empty());
	xe.reset();
	assert(xe.percent() == -1);
	second_total = 500; // One stalled engine invalidates the device-wide result.
	xe.pending = pmu.sample(open);
	xe.pending.wait();
	closed();
	scan(devices, root);
	assert(not xe.pmu.type and xe.percent() < 0);
	auto denied = [](uint32_t, uint64_t, int, int leader) {
		if (leader >= 0) return -1;
		opened.push_back(::open("/dev/null", O_RDONLY));
		return opened.back();
	};
	assert(not pmu.sample(denied).valid());
	closed();
}

int main() {
	Counter counter;
	assert(counter.rate(0, 1000) < 0);
	assert(counter.rate(500, 2000) == 0.5);
	assert(counter.rate(500, 3000) == 0);
	assert(counter.rate(100, 4000) < 0);
	assert(counter.rate(-1, 5000) < 0);
	assert(counter.rate(500, 6000) < 0);
	assert(counter.rate(500, 6000) < 0);
	assert(number("15x") < 0 and number("-5") < 0 and number("") < 0);

	auto pattern = (fs::temp_directory_path() / "btop-intel-XXXXXX").string();
	auto* directory = mkdtemp(pattern.data());
	if (not directory) return 1;
	const fs::path root(directory);
	test_power_pmu(root);
	test_xe_pmu(root);
	const auto accel = root / "accel";
	const auto npu = accel / "accel13/device";
	put(npu / "npu_busy_time_us", "10");
	fs::create_symlink("/drivers/intel_vpu", npu / "driver");
	put(npu / "hwmon/hwmon21/power1_average", "2750000");
	put(accel / "accel0/device/npu_busy_time_us", "99");
	auto units = npus(accel);
	assert(units.size() == 1 and units[0].power.watts() == 2.75);
	assert(units[0].percent(100) < 0);
	assert(units[0].percent(200) == 0);
	put(npu / "npu_busy_time_us", "45");
	assert(units[0].percent(300) == 35);
	assert(units[0].power.watts(true) < 0);
	units[0].reset();
	assert(units[0].percent(400) < 0); // Reopening a hidden NPU starts a fresh interval.
	assert(units[0].percent(500) == 0);
	// Discover both Intel devices and skip unreadable busy counters.
	const auto other = accel / "accel3/device";
	put(other / "npu_busy_time_us", "30");
	fs::create_symlink("/drivers/intel_vpu", other / "driver");
	const auto both = npus(accel);
	assert(both.size() == 2 and both.back().busy == other / "npu_busy_time_us" and both.back().power.path.empty());
	fs::permissions(other / "npu_busy_time_us", fs::perms::none);
	if (access((other / "npu_busy_time_us").c_str(), R_OK) != 0)
		assert(npus(accel).size() == 1);
	fs::remove(npu / "npu_busy_time_us");
	assert(units[0].percent() < 0);

	const auto drm = root / "drm", proc = root / "proc", powercap = root / "powercap";
	const string pci = "0001:47:01.0";
	const auto device = root / pci;
	fs::create_directories(device / "drm/renderD145");
	fs::create_symlink("/drivers/xe", device / "driver");
	for (const auto* node : {"card7", "card7-DP-1", "renderD145"}) {
		fs::create_directories(drm / node);
		fs::create_directory_symlink(device, drm / node / "device");
	}
	fs::create_directories(drm / "card2/device");
	fs::create_symlink("/drivers/i915", drm / "card2/device/driver");
	assert(drm_devices(drm, "i915").size() == 1);
	assert(drm_devices(drm, "xe").size() == 1);
	put(device / "hwmon/hwmon25/energy1_input", "100");
	auto devices = cards(drm, powercap, root / "pmus", root);
	assert(devices.size() == 1 and devices[0].power.energy);
	assert(devices[0].power.watts() < 0);
	assert(devices[0].power.counter.previous == 100);
	assert(devices[0].power.watts(true) < 0 and devices[0].power.counter.previous == -1);
	put(device / "power/runtime_status", "active");
	fs::create_directories(proc / "32/fd");
	for (const auto* fd : {"5", "6", "7", "8"})
		fs::create_symlink(root / "renderD145", proc / "32/fd" / fd);
	auto snapshot = [&](int busy, int total) {
		put(proc / "32/fdinfo/5", client(pci, 8, busy, total));
		put(proc / "32/fdinfo/6", client(pci, 8, busy, total)); // duplicate
		put(proc / "32/fdinfo/7", client(pci, 10, busy / 2, total));
		put(proc / "32/fdinfo/8", client("0000:01:00.0", 11, busy, total));
		scan(devices, proc);
		return devices.front().percent();
	};
	// Failed native discovery on an awake GPU falls back in the same scan.
	devices[0].pmu.type = 42;
	assert(snapshot(0, 100) < 0 and not devices[0].pmu.type);
	assert(snapshot(80, 200) == 60); // (80 + 40) / (100 * 2)
	// An idle Xe card must not be kept awake by fdinfo or device hwmon.
	put(device / "power/runtime_usage", "0");
	put(device / "power/control", "auto");
	put(device / "power/autosuspend_delay_ms", "1000");
	auto& card = devices.front();
	assert(card.watts(true) < 0 and card.power.counter.previous == 100);
	put(card.power.path, "200");
	assert(snapshot(100, 300) == 60 and card.deferred and card.current.empty());
	assert(card.watts(true) < 0 and card.power.counter.previous == 100);
	put(device / "power/runtime_usage", "1");
	assert(snapshot(160, 300) == 60 and not card.deferred);
	card.watts(false);
	assert(card.power.counter.previous == 100);
	card.watts(true);
	assert(card.power.counter.previous == 200);
	put(device / "power/runtime_status", "suspending");
	assert(snapshot(180, 400) < 0 and card.deferred and card.previous.empty());
	put(device / "power/runtime_status", "active");
	devices.front().reset();
	assert(devices.front().previous.empty());
	assert(snapshot(90, 300) < 0); // First visible sample after a gap.
	assert(snapshot(90, 300) < 0);
	assert(snapshot(0, 10) < 0);
	assert(snapshot(200, 110) == 100);
	put(device / "power/runtime_status", "suspended");
	assert(snapshot(240, 210) == 0);
	put(device / "power/runtime_status", "active");
	assert(snapshot(260, 310) < 0);
	// Two render nodes may report the same client ID on different cards.
	const string second_pci = "0002:4a:03.0";
	const auto second = root / second_pci;
	fs::create_directories(second / "drm/renderD161");
	put(second / "power/runtime_status", "active");
	fs::create_symlink("/drivers/xe", second / "driver");
	fs::create_directories(drm / "card23");
	fs::create_directory_symlink(second, drm / "card23/device");
	devices = cards(drm, powercap, root / "pmus", root);
	assert(devices.size() == 2);
	fs::create_symlink(root / "renderD161", proc / "32/fd/9");
	put(proc / "32/fdinfo/9", client(second_pci, 8, 0, 100));
	assert(snapshot(0, 100) < 0 and devices[1].percent() < 0);
	put(proc / "32/fdinfo/9", client(second_pci, 8, 20, 200));
	assert(snapshot(80, 200) == 60 and devices[1].percent() == 10);
	devices[1].enabled = false;
	devices[1].reset();
	assert(snapshot(120, 300) == 30 and devices[1].current.empty());
	devices[1].enabled = true;
	assert(snapshot(160, 400) == 30 and devices[1].percent() < 0);
	fs::remove_all(proc);
	scan(devices, proc);
	assert(devices.front().percent() < 0);

	const auto package = powercap / "intel-rapl:5";
	put(package / "name", "package-2");
	put(package / "energy_uj", "1000");
	put(powercap / "intel-rapl:0/name", "psys");
	assert(package_sensors(powercap).size() == 1);
	assert(package_sensors(powercap).front().path == package / "energy_uj");
	put(package / "intel-rapl:5:4/name", "uncore");
	put(package / "intel-rapl:5:4/energy_uj", "90000");
	assert(graphics_energy(powercap) == package / "intel-rapl:5:4/energy_uj");
	put(powercap / "intel-rapl:6/name", "package-3");
	assert(graphics_energy(powercap).empty());
	assert(package_sensors(powercap).empty());
	put(powercap / "intel-rapl:6/energy_uj", "2000");
	assert(package_sensors(powercap).size() == 2);
	fs::remove_all(root);
}
