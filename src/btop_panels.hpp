// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <algorithm>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace Accelerator {
	// Room excludes space reserved for the remaining boxes' minimum heights.
	inline int panel_height(int minimum, int room, int remaining) {
		return minimum + std::max(0, room - minimum) / remaining;
	}

	// Panel indices put GPUs first. Config names stay stable when
	// the number of GPUs changes; number keys follow the order of the devices.
	struct Panels {
		int gpus, npus;

		int index(std::string_view box) const {
			if (box.size() != 4 or box[3] < '0' or box[3] > '5') return -1;
			const int i = box[3] - '0';
			if (box.starts_with("gpu") and i < gpus) return i;
			if (box.starts_with("npu") and i < npus) return gpus + i;
			return -1;
		}

		std::string name(int i) const {
			return i < gpus ? "gpu" + std::to_string(i) : "npu" + std::to_string(i - gpus);
		}

		std::string for_key(int key) const {
			if (key < 0 or key > 9) return {};
			const int i = key == 0 ? 5 : key - 5;
			return i >= 0 and i < gpus + npus ? name(i) : "";
		}

		int shortcut(int i) const {
			return i >= 0 and i < gpus + npus and i < 6 ? (i + 5) % 10 : -1;
		}

		// Explicit CPU graphs can request data even when both inline meters are off.
		std::vector<uint8_t> active(const std::vector<int>& rows, const std::vector<int>& shown,
		                        std::string_view upper, std::string_view lower) const {
			std::vector<uint8_t> result(gpus + npus);
			for (int i : rows) result[i] = true;
			for (int i : shown) result[i] = true;
			for (auto field : {upper, lower}) {
				if (field.starts_with("gpu-")) std::fill_n(result.begin(), gpus, true);
				else if (int i = index(field); i >= gpus) result[i] = true;
			}
			return result;
		}

		std::vector<int> inline_rows(std::string_view gpu_mode, std::string_view npu_mode,
		                             const std::vector<int>& shown, int room) const {
			std::vector<int> rows;
			for (int i = 0; i < gpus + npus and room > 0; ++i) {
				const auto mode = i < gpus ? gpu_mode : npu_mode;
				if (mode == "Off") continue;
				if (mode == "Auto" and std::ranges::find(shown, i) != shown.end()) continue;
				rows.push_back(i);
				--room;
			}
			return rows;
		}

		static std::string lower_graph(const std::vector<int>& auto_gpus, const std::string& upper) {
			if (not auto_gpus.empty()) return "gpu-totals";
			return upper.starts_with("gpu-") or upper.starts_with("npu") ? "total" : upper;
		}
	};
}
