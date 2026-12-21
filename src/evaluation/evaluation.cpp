#include "evaluation.hpp"
#include <cstdio>
#include <cstdint>
#include <ctime>
#include <iomanip>
#include <locale>
#include <fstream>
#include <sstream>
#include <algorithm>
#include <chrono>

#include <SMesh.h>
#include <SMeshBuffer.h>
#include <IMeshSceneNode.h>

#include "utils/log.hpp"
#include "graphics/irr_driver.hpp"
#include "graphics/material_manager.hpp"
#include "graphics/central_settings.hpp"
#include "tracks/terrain_info.hpp"

#include "graphics/sp/sp_base.hpp"
#include "graphics/sp/sp_mesh.hpp"
#include "graphics/sp/sp_mesh_buffer.hpp"
#include "graphics/sp/sp_mesh_node.hpp"

#include "io/file_manager.hpp"

#include "config/user_config.hpp"
#include "karts/abstract_kart.hpp"
#include "modes/world.hpp"
#include "race/race_manager.hpp"
#include "tracks/track.hpp"
#include "utils/file_utils.hpp"
#include "karts/controller/ghost_controller.hpp"

namespace
{
	struct ZipEntry
	{
		std::string name;
		std::string data;
	};

	uint32_t crc32Buffer(const void* data, size_t size)
	{
		static uint32_t table[256];
		static bool initialized = false;
		if (!initialized)
		{
			for (uint32_t i = 0; i < 256; ++i)
			{
				uint32_t c = i;
				for (int j = 0; j < 8; ++j)
				{
					c = (c & 1u) ? (0xEDB88320u ^ (c >> 1)) : (c >> 1);
				}
				table[i] = c;
			}
			initialized = true;
		}

		const uint8_t* bytes = static_cast<const uint8_t*>(data);
		uint32_t crc = 0xFFFFFFFFu;
		for (size_t i = 0; i < size; ++i)
		{
			crc = table[(crc ^ bytes[i]) & 0xFFu] ^ (crc >> 8);
		}
		return crc ^ 0xFFFFFFFFu;
	}

	void appendU16(std::string& out, uint16_t v)
	{
		out.push_back(static_cast<char>(v & 0xFFu));
		out.push_back(static_cast<char>((v >> 8) & 0xFFu));
	}

	void appendU32(std::string& out, uint32_t v)
	{
		out.push_back(static_cast<char>(v & 0xFFu));
		out.push_back(static_cast<char>((v >> 8) & 0xFFu));
		out.push_back(static_cast<char>((v >> 16) & 0xFFu));
		out.push_back(static_cast<char>((v >> 24) & 0xFFu));
	}

	std::string buildZipArchive(const std::vector<ZipEntry>& entries,
		uint16_t dos_time, uint16_t dos_date)
	{
		std::string archive;
		std::string central_dir;
		std::vector<uint32_t> offsets;
		offsets.reserve(entries.size());

		for (const ZipEntry& entry : entries)
		{
			const uint32_t offset = static_cast<uint32_t>(archive.size());
			offsets.push_back(offset);

			const uint32_t crc = crc32Buffer(entry.data.data(), entry.data.size());
			const uint32_t data_size = static_cast<uint32_t>(entry.data.size());
			const uint16_t name_len = static_cast<uint16_t>(entry.name.size());

			// Local file header
			appendU32(archive, 0x04034B50u);
			appendU16(archive, 20u);       // version needed to extract (2.0)
			appendU16(archive, 0u);        // general purpose bit flag
			appendU16(archive, 0u);        // compression method: STORE
			appendU16(archive, dos_time);
			appendU16(archive, dos_date);
			appendU32(archive, crc);
			appendU32(archive, data_size);
			appendU32(archive, data_size);
			appendU16(archive, name_len);
			appendU16(archive, 0u);        // extra field length
			archive.append(entry.name);
			archive.append(entry.data);

			// Central directory header
			appendU32(central_dir, 0x02014B50u);
			appendU16(central_dir, 20u);   // version made by
			appendU16(central_dir, 20u);   // version needed to extract
			appendU16(central_dir, 0u);    // general purpose bit flag
			appendU16(central_dir, 0u);    // compression method: STORE
			appendU16(central_dir, dos_time);
			appendU16(central_dir, dos_date);
			appendU32(central_dir, crc);
			appendU32(central_dir, data_size);
			appendU32(central_dir, data_size);
			appendU16(central_dir, name_len);
			appendU16(central_dir, 0u);    // extra field length
			appendU16(central_dir, 0u);    // file comment length
			appendU16(central_dir, 0u);    // disk number start
			appendU16(central_dir, 0u);    // internal file attributes
			appendU32(central_dir, 0u);    // external file attributes
			appendU32(central_dir, offset);
			central_dir.append(entry.name);
		}

		const uint32_t cd_offset = static_cast<uint32_t>(archive.size());
		const uint32_t cd_size = static_cast<uint32_t>(central_dir.size());
		const uint16_t count = static_cast<uint16_t>(entries.size());

		archive.append(central_dir);

		// End of central directory record
		appendU32(archive, 0x06054B50u);
		appendU16(archive, 0u);            // disk number
		appendU16(archive, 0u);            // start disk
		appendU16(archive, count);
		appendU16(archive, count);
		appendU32(archive, cd_size);
		appendU32(archive, cd_offset);
		appendU16(archive, 0u);            // comment length

		return archive;
	}

	std::string xmlEscape(const std::string& input)
	{
		std::string out;
		out.reserve(input.size());
		for (char ch : input)
		{
			switch (ch)
			{
			case '&':  out.append("&amp;");  break;
			case '<':  out.append("&lt;");   break;
			case '>':  out.append("&gt;");   break;
			case '"':  out.append("&quot;"); break;
			case '\'': out.append("&apos;"); break;
			default:   out.push_back(ch);    break;
			}
		}
		return out;
	}

	std::string cellRef(unsigned int col, unsigned int row)
	{
		std::string col_str;
		unsigned int c = col + 1;
		while (c > 0)
		{
			--c;
			col_str.insert(col_str.begin(), static_cast<char>('A' + (c % 26)));
			c /= 26;
		}
		return col_str + std::to_string(row);
	}

	std::string formatFixed(double value, int precision = 3)
	{
		std::ostringstream oss;
		oss.imbue(std::locale::classic());
		oss << std::fixed << std::setprecision(precision) << value;
		return oss.str();
	}

	void writeInlineStringCell(std::ostringstream& os, unsigned int col,
		unsigned int row, const std::string& text)
	{
		os << "<c r=\"" << cellRef(col, row) << "\" t=\"inlineStr\"><is><t>"
		   << xmlEscape(text) << "</t></is></c>";
	}

	void writeNumberCell(std::ostringstream& os, unsigned int col,
		unsigned int row, const std::string& num_str)
	{
		os << "<c r=\"" << cellRef(col, row) << "\"><v>" << num_str << "</v></c>";
	}

	std::string buildSummarySheetXml(float driving_time,
		unsigned int wall_collision_count,
		unsigned int fall_rescue_count,
		unsigned int booster_count,
		double outside_time,
		float total_score,
		unsigned int nitro_count,
		double drift_time)
	{
		std::ostringstream os;
		os.imbue(std::locale::classic());
		os << "<?xml version=\"1.0\" encoding=\"UTF-8\" standalone=\"yes\"?>\n"
		   << "<worksheet xmlns=\"http://schemas.openxmlformats.org/spreadsheetml/2006/main\">"
		   << "<dimension ref=\"A1:H2\"/>"
		   << "<sheetViews><sheetView tabSelected=\"1\" workbookViewId=\"0\"/></sheetViews>"
		   << "<sheetFormatPr defaultRowHeight=\"15\"/>"
		   << "<sheetData>";

		os << "<row r=\"1\">";
		writeInlineStringCell(os, 0, 1, "driving time");
		writeInlineStringCell(os, 1, 1, "wall collision");
		writeInlineStringCell(os, 2, 1, "fall rescue");
		writeInlineStringCell(os, 3, 1, "booster count");
		writeInlineStringCell(os, 4, 1, "nitro count");
		writeInlineStringCell(os, 5, 1, "drift time");
		writeInlineStringCell(os, 6, 1, "outside time");
		writeInlineStringCell(os, 7, 1, "total score");
		os << "</row>";

		os << "<row r=\"2\">";
		writeNumberCell(os, 0, 2, formatFixed(driving_time, 3));
		writeNumberCell(os, 1, 2, std::to_string(wall_collision_count));
		writeNumberCell(os, 2, 2, std::to_string(fall_rescue_count));
		writeNumberCell(os, 3, 2, std::to_string(booster_count));
		writeNumberCell(os, 4, 2, std::to_string(nitro_count));
		writeNumberCell(os, 5, 2, formatFixed(drift_time, 3));
		writeNumberCell(os, 6, 2, formatFixed(outside_time, 3));
		writeNumberCell(os, 7, 2, formatFixed(total_score, 3));
		os << "</row>";

		os << "</sheetData></worksheet>";
		return os.str();
	}

	std::string buildInputLogSheetXml(
		const std::vector<Evaluation::InputLogEvent>& events)
	{
		struct InputLogRow
		{
			std::string timestamp;
			std::string drift_action;
			std::string nitro_action;
			std::string booster_action;
		};

		std::vector<InputLogRow> rows;
		rows.reserve(events.size());
		for (const Evaluation::InputLogEvent& ev : events)
		{
			const std::string ts = formatFixed(ev.time, 3);
			const std::string action_name = ev.pressed ? "press" : "release";

			if (!rows.empty() && rows.back().timestamp == ts)
			{
				if (ev.key == Evaluation::KEY_DRIFT && rows.back().drift_action.empty())
				{
					rows.back().drift_action = action_name;
					continue;
				}
				if (ev.key == Evaluation::KEY_NITRO && rows.back().nitro_action.empty())
				{
					rows.back().nitro_action = action_name;
					continue;
				}
				if (ev.key == Evaluation::KEY_BOOSTER && rows.back().booster_action.empty())
				{
					rows.back().booster_action = action_name;
					continue;
				}
			}

			InputLogRow row;
			row.timestamp = ts;
			if (ev.key == Evaluation::KEY_DRIFT)
				row.drift_action = action_name;
			else if (ev.key == Evaluation::KEY_NITRO)
				row.nitro_action = action_name;
			else if (ev.key == Evaluation::KEY_BOOSTER)
				row.booster_action = action_name;
			rows.push_back(row);
		}

		const unsigned int last_row = static_cast<unsigned int>(rows.size()) + 1u;
		std::ostringstream os;
		os.imbue(std::locale::classic());
		os << "<?xml version=\"1.0\" encoding=\"UTF-8\" standalone=\"yes\"?>\n"
		   << "<worksheet xmlns=\"http://schemas.openxmlformats.org/spreadsheetml/2006/main\">"
		   << "<dimension ref=\"A1:D" << last_row << "\"/>"
		   << "<sheetViews><sheetView workbookViewId=\"0\"/></sheetViews>"
		   << "<sheetFormatPr defaultRowHeight=\"15\"/>"
		   << "<sheetData>";

		os << "<row r=\"1\">";
		writeInlineStringCell(os, 0, 1, "timestamp");
		writeInlineStringCell(os, 1, 1, "drift action");
		writeInlineStringCell(os, 2, 1, "nitro action");
		writeInlineStringCell(os, 3, 1, "booster action");
		os << "</row>";

		for (size_t i = 0; i < rows.size(); ++i)
		{
			const unsigned int row_num = static_cast<unsigned int>(i) + 2u;
			const InputLogRow& r = rows[i];

			os << "<row r=\"" << row_num << "\">";
			writeNumberCell(os, 0, row_num, r.timestamp);
			if (!r.drift_action.empty())
				writeInlineStringCell(os, 1, row_num, r.drift_action);
			if (!r.nitro_action.empty())
				writeInlineStringCell(os, 2, row_num, r.nitro_action);
			if (!r.booster_action.empty())
				writeInlineStringCell(os, 3, row_num, r.booster_action);
			os << "</row>";
		}

		os << "</sheetData></worksheet>";
		return os.str();
	}

	std::string buildEvaluationXlsx(float driving_time,
		unsigned int wall_collision_count,
		unsigned int fall_rescue_count,
		unsigned int booster_count,
		double outside_time,
		float total_score,
		unsigned int nitro_count,
		double drift_time,
		const std::vector<Evaluation::InputLogEvent>& input_events,
		const std::tm& local_time)
	{
		const std::string content_types =
			"<?xml version=\"1.0\" encoding=\"UTF-8\" standalone=\"yes\"?>\n"
			"<Types xmlns=\"http://schemas.openxmlformats.org/package/2006/content-types\">"
			"<Default Extension=\"rels\" ContentType=\"application/vnd.openxmlformats-package.relationships+xml\"/>"
			"<Default Extension=\"xml\" ContentType=\"application/xml\"/>"
			"<Override PartName=\"/xl/workbook.xml\" ContentType=\"application/vnd.openxmlformats-officedocument.spreadsheetml.sheet.main+xml\"/>"
			"<Override PartName=\"/xl/worksheets/sheet1.xml\" ContentType=\"application/vnd.openxmlformats-officedocument.spreadsheetml.worksheet+xml\"/>"
			"<Override PartName=\"/xl/worksheets/sheet2.xml\" ContentType=\"application/vnd.openxmlformats-officedocument.spreadsheetml.worksheet+xml\"/>"
			"<Override PartName=\"/xl/styles.xml\" ContentType=\"application/vnd.openxmlformats-officedocument.spreadsheetml.styles+xml\"/>"
			"</Types>";

		const std::string root_rels =
			"<?xml version=\"1.0\" encoding=\"UTF-8\" standalone=\"yes\"?>\n"
			"<Relationships xmlns=\"http://schemas.openxmlformats.org/package/2006/relationships\">"
			"<Relationship Id=\"rId1\" Type=\"http://schemas.openxmlformats.org/officeDocument/2006/relationships/officeDocument\" Target=\"xl/workbook.xml\"/>"
			"</Relationships>";

		const std::string workbook =
			"<?xml version=\"1.0\" encoding=\"UTF-8\" standalone=\"yes\"?>\n"
			"<workbook xmlns=\"http://schemas.openxmlformats.org/spreadsheetml/2006/main\" "
			"xmlns:r=\"http://schemas.openxmlformats.org/officeDocument/2006/relationships\">"
			"<sheets>"
			"<sheet name=\"summary\" sheetId=\"1\" r:id=\"rId1\"/>"
			"<sheet name=\"input_log\" sheetId=\"2\" r:id=\"rId2\"/>"
			"</sheets>"
			"</workbook>";

		const std::string workbook_rels =
			"<?xml version=\"1.0\" encoding=\"UTF-8\" standalone=\"yes\"?>\n"
			"<Relationships xmlns=\"http://schemas.openxmlformats.org/package/2006/relationships\">"
			"<Relationship Id=\"rId1\" Type=\"http://schemas.openxmlformats.org/officeDocument/2006/relationships/worksheet\" Target=\"worksheets/sheet1.xml\"/>"
			"<Relationship Id=\"rId2\" Type=\"http://schemas.openxmlformats.org/officeDocument/2006/relationships/worksheet\" Target=\"worksheets/sheet2.xml\"/>"
			"<Relationship Id=\"rId3\" Type=\"http://schemas.openxmlformats.org/officeDocument/2006/relationships/styles\" Target=\"styles.xml\"/>"
			"</Relationships>";

		const std::string styles =
			"<?xml version=\"1.0\" encoding=\"UTF-8\" standalone=\"yes\"?>\n"
			"<styleSheet xmlns=\"http://schemas.openxmlformats.org/spreadsheetml/2006/main\">"
			"<fonts count=\"1\"><font><sz val=\"11\"/><name val=\"Calibri\"/></font></fonts>"
			"<fills count=\"2\"><fill><patternFill patternType=\"none\"/></fill><fill><patternFill patternType=\"gray125\"/></fill></fills>"
			"<borders count=\"1\"><border><left/><right/><top/><bottom/><diagonal/></border></borders>"
			"<cellStyleXfs count=\"1\"><xf numFmtId=\"0\" fontId=\"0\" fillId=\"0\" borderId=\"0\"/></cellStyleXfs>"
			"<cellXfs count=\"1\"><xf numFmtId=\"0\" fontId=\"0\" fillId=\"0\" borderId=\"0\" xfId=\"0\"/></cellXfs>"
			"<cellStyles count=\"1\"><cellStyle name=\"Normal\" xfId=\"0\" builtinId=\"0\"/></cellStyles>"
			"</styleSheet>";

		const std::string sheet1 = buildSummarySheetXml(
			driving_time, wall_collision_count, fall_rescue_count,
			booster_count, outside_time, total_score, nitro_count, drift_time);
		const std::string sheet2 = buildInputLogSheetXml(input_events);

		const int dos_year = (local_time.tm_year + 1900 >= 1980)
			? (local_time.tm_year + 1900 - 1980) : 0;
		const uint16_t dos_time = static_cast<uint16_t>(
			((local_time.tm_hour & 0x1F) << 11) |
			((local_time.tm_min & 0x3F) << 5) |
			((local_time.tm_sec / 2) & 0x1F));
		const uint16_t dos_date = static_cast<uint16_t>(
			((dos_year & 0x7F) << 9) |
			(((local_time.tm_mon + 1) & 0x0F) << 5) |
			(local_time.tm_mday & 0x1F));

		const std::vector<ZipEntry> entries = {
			{ "[Content_Types].xml", content_types },
			{ "_rels/.rels", root_rels },
			{ "xl/workbook.xml", workbook },
			{ "xl/_rels/workbook.xml.rels", workbook_rels },
			{ "xl/styles.xml", styles },
			{ "xl/worksheets/sheet1.xml", sheet1 },
			{ "xl/worksheets/sheet2.xml", sheet2 }
		};
		return buildZipArchive(entries, dos_time, dos_date);
	}
}

void Evaluation::reset()
{
	//기존 스코어
	m_current_score = 100.0f;
	m_st_index = 0;

	//savecsv용
	m_wall_collision_count = 0;
	m_fall_rescue_count = 0;
	m_booster_count = 0;
	m_nitro_count = 0;
	m_outside_time = 0.0;
	m_drift_time = 0.0;
	m_wall_contact_time = -1.0;
	m_csv_written = false;
	m_key_pressed[0] = false;
	m_key_pressed[1] = false;
	m_prestart_key_held[0] = false;
	m_prestart_key_held[1] = false;
	m_input_events.clear();

	clearRouteChunks();
}

AbstractKart* Evaluation::getEvaluationKart() const
{
	World* world = World::getWorld();

	if (!world)
		return nullptr;

	if (RaceManager::get()->isWatchingReplay())
	{
		return world->getNumKarts() > 0 ? world->getKart(0) : nullptr;
	}

	return world->getLocalPlayerKart(0);
}

bool Evaluation::isEvaluatingKart(const AbstractKart* kart) const
{
	World* world = World::getWorld();

	if (!UserConfigParams::m_course_evaluation ||
		!RaceManager::get()->isTimeTrialMode() ||
		!world ||
		!kart ||
		kart != getEvaluationKart() ||
		!world->isActiveRacePhase() ||
		kart->hasFinishedRace() ||
		kart->isEliminated() ||
		m_csv_written)
	{
		return false;
	}

	if (RaceManager::get()->isWatchingReplay())
	{
		const GhostController* ghost = dynamic_cast<const GhostController*>(kart->getController());

		return ghost && !ghost->isReplayEnd();
	}

	return true;
}

bool Evaluation::isRecordingKart(const AbstractKart* kart) const
{
	// 실제 주행에서만 충돌·구조 횟수를 기록합니다.
	return !RaceManager::get()->isWatchingReplay() &&
		isEvaluatingKart(kart);
}

void Evaluation::loadTrackReference(
	const std::string& track_name)
{
	// 이전 트랙의 기준 좌표가 남지 않도록 초기화합니다.
	m_st_point.clear();
	m_st_index = 0;

	std::string csv_name;

	if (track_name == "hacienda")
	{
		csv_name = "hacienda_comparison.csv";
	}
	else if (track_name == "lighthouse")
	{
		csv_name = "lighthouse_comparison.csv";
	}
	else
	{
		return;
	}

#if defined(ANDROID) || defined(__ANDROID__)
	const std::string csv_path = file_manager->getUserConfigFile(csv_name);
#else
	const std::string csv_path = "../../../data/evaluation/" + csv_name;
#endif

	Log::info("Evaluation", "csv path='%s', exists=%d", csv_path.c_str(), (int)file_manager->fileExists(csv_path));

	loadWorldRecordCSV(csv_path);
}

void Evaluation::onWallContact(double race_time)
{
	if (m_wall_contact_time < 0.0 || race_time - m_wall_contact_time >= 0.5)
	{
		++m_wall_collision_count;
	}

	m_wall_contact_time = race_time;
}

void Evaluation::onFallRescue()
{
	++m_fall_rescue_count;
}

void Evaluation::onBoosterUsed(double race_time)
{
	++m_booster_count;
	m_input_events.push_back({ race_time, KEY_BOOSTER, true });
}

void Evaluation::onNitroCollected(unsigned int small_equivalent_count)
{
	m_nitro_count += small_equivalent_count;
}

void Evaluation::onDriftTick(double dt)
{
	if (dt > 0.0)
	{
		m_drift_time += dt;
	}
}

void Evaluation::onKeyAction(const AbstractKart* kart, KeyType key, bool pressed)
{
	const int idx = static_cast<int>(key);
	if (idx < 0 || idx >= 2 || !kart)
	{
		return;
	}

	World* world = World::getWorld();
	if (!UserConfigParams::m_course_evaluation ||
		!RaceManager::get()->isTimeTrialMode() ||
		RaceManager::get()->isWatchingReplay() ||
		!world ||
		kart != getEvaluationKart() ||
		kart->hasFinishedRace() ||
		kart->isEliminated() ||
		m_csv_written)
	{
		return;
	}

	if (!world->isActiveRacePhase())
	{
		if (world->getPhase() < WorldStatus::GO_PHASE)
		{
			m_prestart_key_held[idx] = pressed;
		}
		else if (!pressed && m_key_pressed[idx])
		{
			m_key_pressed[idx] = false;
			m_input_events.push_back({ static_cast<double>(world->getTime()), key, false });
		}
		return;
	}

	m_prestart_key_held[idx] = false;
	if (pressed && !m_key_pressed[idx])
	{
		m_key_pressed[idx] = true;
		m_input_events.push_back({ static_cast<double>(world->getTime()), key, true });
	}
	else if (!pressed && m_key_pressed[idx])
	{
		m_key_pressed[idx] = false;
		m_input_events.push_back({ static_cast<double>(world->getTime()), key, false });
	}
}

void Evaluation::syncPrestartKeys(const AbstractKart* kart)
{
	if (!isRecordingKart(kart))
	{
		return;
	}

	World* world = World::getWorld();
	const double race_time = static_cast<double>(world->getTime());
	for (int idx = 0; idx < 2; ++idx)
	{
		if (m_prestart_key_held[idx])
		{
			m_prestart_key_held[idx] = false;
			if (!m_key_pressed[idx])
			{
				m_key_pressed[idx] = true;
				m_input_events.push_back({ race_time, static_cast<KeyType>(idx), true });
			}
		}
	}
}

void Evaluation::loadWorldRecordCSV(const std::string& filename)
{
	m_st_point.clear();
	m_st_index = 0;

	std::ifstream file(filename);
	Log::info("Evaluation", "evaluation track='%s'", filename.c_str());
	if (!file.is_open())
	{
		Log::error("Evaluation", "Failed to open world record CSV file : % s", filename.c_str());
		return;
	}

	std::string line;
	std::getline(file, line); // Skip header line

	while (std::getline(file, line))
	{
		if (line.empty()) continue;

		std::istringstream ss(line);
		std::string token;
		StandardPoint st_point;
		float x, y, z;

		if (std::getline(ss, token, ','))
		{
			st_point.time = std::stof(token);
		}
		if (std::getline(ss, token, ','))
		{
			x = std::stof(token);
		}
		if (std::getline(ss, token, ','))
		{
			y = std::stof(token);
		}
		if (std::getline(ss, token, ','))
		{
			z = std::stof(token);
		}

		st_point.pos = Vec3(x, y, z);
		m_st_point.push_back(st_point);
	}
	Log::info("Evaluation", " 좌표 로드 완료 %d", m_st_point.size());
}

Result Evaluation::getDistance(const Vec3& Player, const Vec3& st_A)
{
	float st_A_y = st_A.getY();
	float p_y = Player.getY();
	if (p_y - st_A_y > 1.25f || st_A_y - p_y > 1.25f)
	{
		Log::info("Evaluation", "Y축 차이");
		return { true, 0.1 };
	}
	float distanceA = (st_A - Player).length();
	if (distanceA > 2.5f)
	{
		return { true, 0.1 };
	}
	return { false, 0.0 };
}

void Evaluation::update(const Vec3& Player, float elapsed_time)
{
	if (m_st_point.empty())
	{
		return;
	}

	int search_index = 100;
	int start_st = std::max(0, m_st_index - search_index);
	int end_st = std::min((int)m_st_point.size() - 1, m_st_index + search_index);
	float min_distance = 500;
	for (int i = start_st; i <= end_st; i++)
	{
		float distance = (Player - m_st_point[i].pos).length();
		if (distance < min_distance)
		{
			min_distance = distance;
			m_st_index = i;
		}
	}

	updateRouteVisibility();

	Vec3 st_A = m_st_point[m_st_index].pos;

	const Result result = getDistance(Player, st_A);

	if (result.RouteDeviation)
	{
		m_outside_time += elapsed_time;

		m_current_score -= result.SubScore;
		if (m_current_score < 0.0f)
		{
			m_current_score = 0.0f;
		}
		Log::info("Current Score", "%f", m_current_score);
	}
}

void Evaluation::recordcsv(float driving_time)
{
	if (m_csv_written)
	{
		return;
	}

	for (int idx = 0; idx < 2; ++idx)
	{
		if (m_key_pressed[idx])
		{
			m_key_pressed[idx] = false;
			m_input_events.push_back({ static_cast<double>(driving_time), static_cast<KeyType>(idx), false });
		}
	}

#if defined(ANDROID) || defined(__ANDROID__)
	const char* platform = "android";
	const std::string result_dir = file_manager->getUserConfigDir();

#elif defined(_WIN32) || defined(WIN32)
	const char* platform = "windows";
	const std::string result_dir = file_manager->getUserConfigDir();

#else
	const char* platform = "unknown";
	const std::string result_dir = file_manager->getUserConfigDir();
#endif

	const auto now = std::chrono::system_clock::now();
	const std::time_t now_time = std::chrono::system_clock::to_time_t(now);
	const std::tm* local_time = std::localtime(&now_time);

	if (!local_time)
	{
		Log::error("Evaluation", "Could not get local time.");
		return;
	}

	char datetime[32];

	if (std::strftime(datetime, sizeof(datetime), "%Y%m%d_%H%M%S", local_time) == 0)
	{
		Log::error("Evaluation", "Could not format date/time.");
		return;
	}

	const auto milliseconds = std::chrono::duration_cast<std::chrono::milliseconds>(now.time_since_epoch()).count() % 1000;

	const std::string track = Track::getCurrentTrack()->getIdent();

	std::ostringstream filename;
	filename.imbue(std::locale::classic());

	filename << datetime << std::setfill('0') << std::setw(3) << milliseconds << "_" << track << "_" << platform << ".xlsx";

	const std::string path = result_dir + filename.str();

	const std::string content = buildEvaluationXlsx(
		driving_time,
		m_wall_collision_count,
		m_fall_rescue_count,
		m_booster_count,
		m_outside_time,
		m_current_score,
		m_nitro_count,
		m_drift_time,
		m_input_events,
		*local_time);

	FILE* file = FileUtils::fopenU8Path(path, "wb");

	if (!file)
	{
		Log::error("Evaluation", "Could not open '%s'.", path.c_str());
		return;
	}

	const bool written = std::fwrite(content.data(), 1, content.size(), file) == content.size();

	const int close_result = std::fclose(file);

	if (!written || close_result != 0)
	{
		Log::error("Evaluation", "Could not write '%s'.", path.c_str());
		return;
	}

	m_csv_written = true;

	Log::info("Evaluation", "Saved result XLSX: '%s'.", path.c_str());
}

void Evaluation::render()
{
	clearRouteChunks();

	if (m_st_point.size() < 2 || !irr_driver)
	{
		return;
	}

	const size_t step = ROUTE_CHUNK_POINTS - 1;
	for (size_t start = 0; start + 1 < m_st_point.size(); start += step)
	{
		const size_t end = std::min(start + ROUTE_CHUNK_POINTS, m_st_point.size());

		// 다음 조각과 연결되도록 step이 chunk 크기보다 한 점 작습니다.
		m_route_chunks.push_back(createRouteChunk(start, end));
	}

	updateRouteVisibility();
}

irr::scene::ISceneNode* Evaluation::createRouteChunk(size_t start, size_t end)
{
	if (!irr_driver)
	{
		return nullptr;
	}

	irr::scene::ISceneManager* smgr = irr_driver->getSceneManager();
	if (!smgr)
	{
		return nullptr;
	}

	irr::scene::SMeshBuffer* buffer = new irr::scene::SMeshBuffer();
	buffer->Material.Lighting = false;
	buffer->Material.BackfaceCulling = false;
	buffer->Material.MaterialType = irr::video::EMT_TRANSPARENT_VERTEX_ALPHA;
	buffer->Material.ZWriteEnable = false;

	const irr::video::SColor lineColor(96, 255, 0, 0);
	const float width = 2.35f;
	const float lift = 0.1f;

	for (size_t i = start; i < end; ++i)
	{
		const Vec3 pos = m_st_point[i].pos;

		TerrainInfo terrain;
		terrain.update(pos + Vec3(0.0f, 5.0f, 0.0f));

		Vec3 surface(terrain.getHitPoint());
		Vec3 normal = terrain.getNormal();

		if (normal.length() < 0.001f)
		{
			surface = pos;
			normal = Vec3(0.0f, 1.0f, 0.0f);
		}
		else
		{
			normal.normalize();
		}

		Vec3 direction;
		if (i + 1 < m_st_point.size())
		{
			direction = m_st_point[i + 1].pos - pos;
		}
		else if (i > 0)
		{
			direction = pos - m_st_point[i - 1].pos;
		}

		direction -= normal * direction.dot(normal);
		if (direction.length() < 0.001f)
		{
			continue;
		}

		direction.normalize();
		Vec3 right = direction.cross(normal);
		if (right.length() < 0.001f)
		{
			continue;
		}

		right.normalize();

		const Vec3 center = surface + normal * lift;
		const Vec3 left_pos = center - right * width;
		const Vec3 right_pos = center + right * width;

		buffer->Vertices.push_back(irr::video::S3DVertex(left_pos.getX(), left_pos.getY(), left_pos.getZ(), normal.getX(), normal.getY(), normal.getZ(), lineColor, 0, 0));

		buffer->Vertices.push_back(irr::video::S3DVertex(right_pos.getX(), right_pos.getY(), right_pos.getZ(), normal.getX(), normal.getY(), normal.getZ(), lineColor, 1, 0));
	}

	const irr::u32 segment_count = buffer->Vertices.size() / 2;
	if (segment_count < 2)
	{
		buffer->drop();
		return nullptr;
	}

	for (irr::u32 i = 0; i + 1 < segment_count; ++i)
	{
		const irr::u32 idx = i * 2;

		buffer->Indices.push_back(idx);
		buffer->Indices.push_back(idx + 1);
		buffer->Indices.push_back(idx + 2);

		buffer->Indices.push_back(idx + 1);
		buffer->Indices.push_back(idx + 3);
		buffer->Indices.push_back(idx + 2);
	}

	buffer->recalculateBoundingBox();

	irr::scene::SMesh* mesh = new irr::scene::SMesh();
	mesh->addMeshBuffer(buffer);
	mesh->recalculateBoundingBox();

	buffer->drop();

	irr::scene::ISceneNode* node = nullptr;
	bool using_spmesh = false;

#ifndef SERVER_ONLY
	if (CVS->isGLSL())
	{
		SP::SPMesh* spm = SP::convertEVTStandard(mesh, &lineColor);
		if (spm)
		{
            // convertEVTStandard selects a solid material; use alpha blending
            // explicitly so the route's vertex alpha is respected.
            for (irr::u32 i = 0; i < spm->getMeshBufferCount(); ++i)
            {
                spm->getSPMeshBuffer(i)->setSTKMaterial(
                    material_manager->getDefaultSPMaterial("alphablend"));
            }
			SP::SPMeshNode* spmn = new SP::SPMeshNode(
				spm, smgr->getRootSceneNode(), smgr, -1, "evaluation_route");

			spmn->setMesh(spm);
			spm->drop();

			node = spmn;
			spmn->drop();
			using_spmesh = true;
		}
	}
	else
#endif
	{
		node = smgr->addMeshSceneNode(mesh);
	}

	if (!using_spmesh)
	{
		if (node)
		{
			node->setMaterialFlag(irr::video::EMF_LIGHTING, false);
			node->setMaterialFlag(irr::video::EMF_BACK_FACE_CULLING, false);
			node->setMaterialFlag(irr::video::EMF_ZWRITE_ENABLE, false);
			node->setAutomaticCulling(irr::scene::EAC_OFF);
		}

		mesh->drop();
	}

	if (node)
		node->setVisible(false);

	return node;
}

void Evaluation::clearRouteChunks()
{
	for (irr::scene::ISceneNode* node : m_route_chunks)
	{
		if (node)
		{
			node->remove();
		}
	}
	m_route_chunks.clear();
	m_active_route_chunk = -1;
}

void Evaluation::updateRouteVisibility()
{
	if (m_route_chunks.empty() || m_st_point.empty())
	{
		return;
	}

	const size_t step = ROUTE_CHUNK_POINTS - 1;
	size_t point_index;
	if (m_st_index > 0)
	{
		point_index = static_cast<size_t>(m_st_index);
	}
	else
	{
		point_index = 0;
	}

	point_index = std::min(point_index, m_st_point.size() - 1);

	const size_t current_chunk = std::min(point_index / step, m_route_chunks.size() - 1);

	if (static_cast<int>(current_chunk) == m_active_route_chunk)
	{
		return;
	}

	m_active_route_chunk = static_cast<int>(current_chunk);

	for (size_t i = 0; i < m_route_chunks.size(); ++i)
	{
		if (!m_route_chunks[i])
		{
			continue;
		}
		// 현재 조각과 바로 다음 조각을 표시합니다.
		const bool visible = i == current_chunk || i == current_chunk + 1;

		m_route_chunks[i]->setVisible(visible);
	}
}