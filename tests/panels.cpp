// SPDX-License-Identifier: Apache-2.0
#include "../src/btop_panels.hpp"
#include <cassert>
#ifdef GPU_SUPPORT
#include "../src/btop_shared.hpp"
#endif

int main() {
	const Accelerator::Panels both{1, 1};
	assert(both.for_key(5) == "gpu0");
	assert(both.for_key(6) == "npu0");
	assert(both.for_key(0).empty());
	assert(both.index("gpu0") == 0 and both.index("npu0") == 1);
	assert(both.index("gpu1") == -1 and both.index("npu1") == -1);
	assert(both.index("npu") == -1 and both.index("gpu-") == -1);
	assert(both.inline_rows("Auto", "Auto", {0}, 4) == std::vector<int>{1});
	assert(both.inline_rows("Auto", "Auto", {1}, 4) == std::vector<int>{0});
	assert(both.inline_rows("Auto", "Auto", {0, 1}, 4).empty());
	assert(both.inline_rows("Auto", "Auto", {}, 0).empty());
	assert(both.inline_rows("Auto", "Auto", {}, 1).size() == 1);
	assert(both.inline_rows("Off", "Off", {}, 4).empty());
	assert(both.inline_rows("On", "On", {0, 1}, 4).size() == 2);
	assert(both.inline_rows("Off", "Auto", {}, 4) == std::vector<int>{1});
	assert(both.inline_rows("Auto", "Off", {}, 4) == std::vector<int>{0});
	assert(both.inline_rows("Auto", "On", {0, 1}, 4) == std::vector<int>{1});
	assert(both.inline_rows("On", "Auto", {0, 1}, 4) == std::vector<int>{0});
	assert(both.active({}, {}, "npu0", "Auto") == std::vector<uint8_t>({false, true}));
	assert(both.active({}, {1}, "total", "gpu-average") == std::vector<uint8_t>({true, true}));
	assert(both.active({0}, {}, "total", "npu1") == std::vector<uint8_t>({true, false}));
	assert(both.active({}, {}, "total", "Auto") == std::vector<uint8_t>({false, false}));
	assert(both.lower_graph({}, "total") == "total");
	assert(both.lower_graph({}, "npu0") == "total");
	assert(both.lower_graph({0}, "gpu-average") == "gpu-totals");
	assert(both.lower_graph({0}, "gpu-totals") == "gpu-totals");
	assert(both.lower_graph({}, "gpu-totals") == "total");
	const Accelerator::Panels npu_only{0, 1};
	assert(npu_only.for_key(5) == "npu0" and npu_only.index("gpu0") == -1);
	assert(npu_only.inline_rows("Off", "Auto", {}, 1) == std::vector<int>{0});
	assert(npu_only.active({}, {}, "total", "npu0") == std::vector<uint8_t>{true});
	assert(npu_only.active({}, {}, "total", "gpu-totals") == std::vector<uint8_t>{false});
#ifdef GPU_SUPPORT
	// Device indices are shared by the UI; the collectors own separate histories.
	vector<Gpu::gpu_info> gpus(1);
	gpus[0].gpu_percent.at("gpu-totals").push_back(12);
	gpus[0].supported_functions.pwr_usage = false;
	vector<Npu::npu_info> npus(2);
	npus[0].utilization.push_back(35);
	npus[0].has_power = true;
	npus[0].pwr_usage = 2750;
	npus[0].pwr_percent = 55;
	const Accelerator::Data data{gpus, npus};
	const auto gpu = data.reading(both.index("gpu0"));
	const auto npu = data.reading(both.index("npu0"));
	assert(gpu.gpu == &gpus[0] and gpu.percent() == 12 and not gpu.has_power);
	assert(npu.gpu == nullptr and npu.percent() == 35 and npu.has_power);
	assert(npu.milliwatts == 2750 and npu.power_percent == 55);
	assert(data.reading(2).percent() == -1);
	const vector<Gpu::gpu_info> no_gpus;
	const Accelerator::Data independent{no_gpus, npus};
	assert(independent.reading(npu_only.index("npu0")).percent() == 35);
	npus[0].utilization.push_back(70);
	assert(npu.percent() == 70 and gpu.percent() == 12);

	// Xe and NPU meters stay visible while Auto mirrors the CPU, even
	// when the Xe client count or utilization changes between samples.
	gpus[0].source = Gpu::UtilizationSource::xe_pmu;
	assert(string(gpu.meter_label()) == "GPU " and string(npu.meter_label()) == "NPU ");
	const auto meters = both.inline_rows("Auto", "Auto", {}, 2);
	assert(meters == vector<int>({0, 1}));
	assert(both.lower_graph(data.graph_gpus(true, meters, {}), "total") == "total");
	gpus[0].source = Gpu::UtilizationSource::xe_clients;
	assert(string(gpu.meter_label()) == "GPU*");
	gpus[0].gpu_percent.at("gpu-totals").push_back(-1);
	assert(both.lower_graph(data.graph_gpus(true, meters, {}), "total") == "total");
	assert(both.lower_graph(data.graph_gpus(true, meters, {}), "user") == "user");
	assert(data.graph_gpus(false, {}, {0}) == vector<int>{0});
	assert(npu_only.lower_graph(independent.graph_gpus(true, {0}, {}), "total") == "total");
	assert(both.lower_graph(data.graph_gpus(true, {1}, {0}), "total") == "total");

	// On mixed systems Auto can still select a GPU with device-wide readings.
	gpus.emplace_back();
	const Accelerator::Panels mixed{2, 1};
	const auto rows = mixed.inline_rows("Auto", "Auto", {}, 3);
	assert(data.graph_gpus(true, rows, {}) == vector<int>{1});
	assert(mixed.lower_graph(data.graph_gpus(true, rows, {}), "total") == "gpu-totals");
	assert(data.graph_gpus(false, rows, {0}) == vector<int>({0, 1}));
	assert(data.graph_gpus(true, rows, {1}).empty());
	assert(data.graph_gpus(true, {0}, {}).empty());
	gpus[0].source = Gpu::UtilizationSource::device;
	assert(data.graph_gpus(true, {0}, {}) == vector<int>{0});
	assert(data.graph_gpus(true, rows, {0}) == vector<int>{1});
#endif
	const Accelerator::Panels many{4, 2};
	assert(many.for_key(0) == "npu1");
	assert(many.shortcut(5) == 0 and many.shortcut(6) == -1);
	for (int i = 0; i < 6; ++i)
		assert(many.index(many.name(i)) == i);
	for (int height = 24; height <= 120; ++height) {
		const int cpu = Accelerator::panel_height(8, height - 16, 3);
		const int gpu = Accelerator::panel_height(8, height - cpu - 8, 2);
		const int npu = Accelerator::panel_height(8, height - cpu - gpu, 1);
		assert(cpu >= 8 and gpu >= 8 and npu >= 8);
		assert(cpu + gpu + npu == height and npu - cpu <= 1);
	}
}
