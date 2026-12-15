#include "../log/CLogger.h"
#include "CAkShareProvider.h"
#include "PythonValues.h"
#include <algorithm>
#include <chrono>
#include <cmath>
#include <ctime>
#include <iomanip>
#include <limits>
#include <iostream>
#include <sstream>
namespace provider
{
	static int Integer(PyObject* row, const char* name)
	{
		return static_cast<int>(Fixed(row, name, 0));
	}
	static std::vector<std::string> StringList(PyObject* row, const char* name)
	{
		std::vector<std::string> result;
		PyObject* values = PyDict_GetItemString(row, name);
		if ((nullptr == values) || (0 == PyList_Check(values)))
		{
			return result;
		}
		result.reserve(static_cast<std::size_t>(PyList_Size(values)));
		for (Py_ssize_t nIndex = 0; PyList_Size(values) > nIndex; ++nIndex)
		{
			PyObject* value = PyList_GetItem(values, nIndex);
			const char* pValue = nullptr != value ? PyUnicode_AsUTF8(value) : nullptr;
			if (nullptr != pValue)
			{
				result.emplace_back(pValue);
			}
			else
			{
				PyErr_Clear();
			}
		}
		return result;
	}
	static market::CSecurity Security(const std::string& strCode)
	{
		market::CSecurity security;
		security.m_code = strCode;
		if (strCode.starts_with('6'))
		{
			security.m_market = market::Exchange::sse;
		}
		else if (strCode.starts_with('0') || strCode.starts_with('3'))
		{
			security.m_market = market::Exchange::szse;
		}
		else
		{
			security.m_market = market::Exchange::bse;
		}
		return security;
	}
	static std::int64_t NowMilliseconds()
	{
		return std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::system_clock::now().time_since_epoch()).count();
	}
	void CAkShareProvider::PopulateSecurityAliases(std::vector<market::CSecurityInfo>& securityInfos)
	{
		if (nullptr == m_provider)
		{
			return;
		}
		PyGILState_STATE gil = PyGILState_Ensure();
		PyObject* names = PyList_New(0);
		if (nullptr != names)
		{
			for (const auto& info : securityInfos)
			{
				PyObject* name = PyUnicode_FromStringAndSize(info.m_name.data(), static_cast<Py_ssize_t>(info.m_name.size()));
				bool appended = nullptr != name && 0 == PyList_Append(names, name);
				Py_XDECREF(name);
				if (!appended)
				{
					break;
				}
			}
			if (static_cast<Py_ssize_t>(securityInfos.size()) == PyList_Size(names))
			{
				PyObject* aliases = PyObject_CallMethod(static_cast<PyObject*>(m_provider), "security_aliases", "O", names);
				if (nullptr != aliases && 0 != PyList_Check(aliases) && PyList_Size(names) == PyList_Size(aliases))
				{
					for (Py_ssize_t index = 0; PyList_Size(aliases) > index; ++index)
					{
						PyObject* row = PyList_GetItem(aliases, index);
						if (0 != PyDict_Check(row))
						{
							market::CSecurityInfo& info = securityInfos[static_cast<std::size_t>(index)];
							info.m_pinyin_full_aliases = StringList(row, "pinyin_full_aliases");
							info.m_pinyin_short_aliases = StringList(row, "pinyin_short_aliases");
						}
					}
				}
				Py_XDECREF(aliases);
			}
			Py_DECREF(names);
		}
		if (nullptr != PyErr_Occurred())
		{
			LogPythonFailure("security name aliases");
		}
		PyGILState_Release(gil);
	}

	bool CAkShareProvider::RefreshSecurityInfos(bool marketScanEnabled)
	{
		if (nullptr == m_provider)
		{
			return false;
		}
		PyGILState_STATE gil = PyGILState_Ensure();
		PyObject* values = PyObject_CallMethod(static_cast<PyObject*>(m_provider), "instruments", "i", static_cast<int>(marketScanEnabled));
		std::vector<market::CSecurityInfo> securityInfos;
		std::string failure;
		if ((nullptr != values) && (0 != PyList_Check(values)))
		{
			for (Py_ssize_t i = 0; i < PyList_Size(values); ++i)
			{
				PyObject* row = PyList_GetItem(values, i);
				PyObject* symbolValue = PyDict_Check(row) ? PyDict_GetItemString(row, "symbol") : nullptr;
				PyObject* nameValue = PyDict_Check(row) ? PyDict_GetItemString(row, "name") : nullptr;
				if (nullptr == symbolValue)
				{
					continue;
				}
				const char* symbol = PyUnicode_AsUTF8(symbolValue);
				if (nullptr == symbol)
				{
					continue;
				}
				market::CSecurityInfo info;
				info.m_security.m_code = symbol;
				if (nullptr != nameValue)
				{
					const char* pName = PyUnicode_AsUTF8(nameValue);
					if (nullptr != pName)
					{
						info.m_name = pName;
					}
				}
				info.m_pinyin_full_aliases = StringList(row, "pinyin_full_aliases");
				info.m_pinyin_short_aliases = StringList(row, "pinyin_short_aliases");
				std::string strExchange = String(row, "exchange");
				std::string kind = String(row, "kind");
				if ("a_share" == kind)
				{
					info.m_kind = market::SecurityKind::aShare;
				}
				else if ("index" == kind)
				{
					info.m_kind = market::SecurityKind::index;
				}
				else if ("fund" == kind)
				{
					info.m_kind = market::SecurityKind::fund;
				}
				else if ("convertible_bond" == kind)
				{
					info.m_kind = market::SecurityKind::convertibleBond;
				}
				if ("HKEX" == strExchange)
				{
					info.m_security.m_market = market::Exchange::hkex;
				}
				else if ("BSE" == strExchange)
				{
					info.m_security.m_market = market::Exchange::bse;
				}
				else if ("SSE" == strExchange || info.m_security.m_code.starts_with('6'))
				{
					info.m_security.m_market = market::Exchange::sse;
				}
				else if ("SZSE" == strExchange || info.m_security.m_code.starts_with('0') || info.m_security.m_code.starts_with('3'))
				{
					info.m_security.m_market = market::Exchange::szse;
				}
				else
				{
					info.m_security.m_market = market::Exchange::bse;
				}
				securityInfos.emplace_back(std::move(info));
			}
		}
		if (securityInfos.empty())
		{
			failure = LogPythonFailure("instrument directory refresh");
		}
		Py_XDECREF(values);
		PyGILState_Release(gil);
		std::lock_guard<std::mutex> lck(m_state_mutex);
		if (securityInfos.empty())
		{
			if (m_security_infos.empty())
			{
				SetStatus({ false, failure });
			}
			return false;
		}
		m_security_infos = std::move(securityInfos);
		SetStatus({ true, "ready" });
		return true;
	}
	std::vector<market::CSecurityInfo> CAkShareProvider::QuerySecurityInfos() const
	{
		std::lock_guard<std::mutex> lck(m_state_mutex);
		return m_security_infos;
	}
	std::vector<market::CSector> CAkShareProvider::QuerySectors(market::SectorType type)
	{
		std::lock_guard<std::mutex> lck(m_state_mutex);
		if ((market::SectorType::industry != type) || (nullptr == m_provider))
		{
			return {};
		}
		std::chrono::steady_clock::time_point now = std::chrono::steady_clock::now();
		if (!m_sectors.empty() && (now < m_sector_expiry))
		{
			return m_sectors;
		}
		PyGILState_STATE gil = PyGILState_Ensure();
		PyObject* result = PyObject_CallMethod(static_cast<PyObject*>(m_provider), "industry_sectors", "i", 1);
		bool bOk = (nullptr != result) && (0 != PyList_Check(result));
		std::string failure;
		std::vector<market::CSector> sectors;
		if (bOk)
		{
			sectors.reserve(static_cast<std::size_t>(PyList_Size(result)));
			std::int64_t nSnapshotTime = NowMilliseconds();
			for (Py_ssize_t nIndex = 0; nIndex < PyList_Size(result); ++nIndex)
			{
				PyObject* row = PyList_GetItem(result, nIndex);
				if (0 == PyDict_Check(row))
				{
					continue;
				}
				market::CSector sector;
				sector.m_type = type;
				sector.m_code = String(row, "code");
				sector.m_name = String(row, "name");
				if (sector.m_code.empty() || sector.m_name.empty())
				{
					continue;
				}
				sector.m_change_percent = Fixed(row, "change_percent", sector.m_percent_scale);
				sector.m_rising_count = Integer(row, "rising_count");
				sector.m_falling_count = Integer(row, "falling_count");
				sector.m_flat_count = Integer(row, "flat_count");
				sector.m_member_count = Integer(row, "member_count");
				sector.m_leading_name = String(row, "leading_name");
				sector.m_leading_security = Security(String(row, "leading_symbol"));
				sector.m_snapshot_time = nSnapshotTime;
				sectors.emplace_back(std::move(sector));
			}
			bOk = !sectors.empty();
		}
		if (!bOk)
		{
			failure = LogPythonFailure("Shenwan industry index quotes");
		}
		Py_XDECREF(result);
		PyGILState_Release(gil);
		if (bOk)
		{
			m_sectors = std::move(sectors);
			m_sector_expiry = now + std::chrono::seconds(60);
		}
		SetStatus({ bOk, bOk ? "ready" : failure });
		return bOk ? m_sectors : std::vector<market::CSector>{};
	}
	market::CSectorConstituents CAkShareProvider::QuerySectorConstituents(market::SectorType type, const std::string& strSectorCode)
	{
		std::lock_guard<std::mutex> lck(m_state_mutex);
		market::CSectorConstituents value;
		if ((market::SectorType::industry != type) || strSectorCode.empty() || (nullptr == m_provider))
		{
			return value;
		}
		std::chrono::steady_clock::time_point now = std::chrono::steady_clock::now();
		const auto cacheIter = m_sector_constituents.find(strSectorCode);
		const auto expiryIter = m_sector_constituent_expiry.find(strSectorCode);
		if ((m_sector_constituents.end() != cacheIter) && (m_sector_constituent_expiry.end() != expiryIter) && (now < expiryIter->second))
		{
			return cacheIter->second;
		}
		const auto sectorIter = std::find_if(m_sectors.begin(), m_sectors.end(), [&strSectorCode](const market::CSector& sector)
		{
			return strSectorCode == sector.m_code;
		});
		if (m_sectors.end() == sectorIter)
		{
			return value;
		}
		value.m_sector = *sectorIter;
		PyGILState_STATE gil = PyGILState_Ensure();
		PyObject* result = PyObject_CallMethod(static_cast<PyObject*>(m_provider), "industry_constituents", "ss", sectorIter->m_name.c_str(), strSectorCode.c_str());
		bool bOk = (nullptr != result) && (0 != PyList_Check(result));
		std::string failure;
		if (bOk)
		{
			value.m_securities.reserve(static_cast<std::size_t>(PyList_Size(result)));
			for (Py_ssize_t nIndex = 0; nIndex < PyList_Size(result); ++nIndex)
			{
				PyObject* row = PyList_GetItem(result, nIndex);
				if (0 == PyDict_Check(row))
				{
					continue;
				}
				market::CSecurityInfo info;
				info.m_security = Security(String(row, "symbol"));
				info.m_name = String(row, "name");
				const auto infoIter = std::find_if(m_security_infos.begin(), m_security_infos.end(), [&info](const market::CSecurityInfo& current)
				{
					return current.m_security == info.m_security;
				});
				if (m_security_infos.end() != infoIter)
				{
					info.m_pinyin_full_aliases = infoIter->m_pinyin_full_aliases;
					info.m_pinyin_short_aliases = infoIter->m_pinyin_short_aliases;
				}
				if (info.m_security.IsValid())
				{
					value.m_securities.emplace_back(std::move(info));
				}
			}
			bOk = !value.m_securities.empty();
		}
		if (!bOk)
		{
			failure = LogPythonFailure("Eastmoney stock_board_industry_cons_em");
		}
		Py_XDECREF(result);
		PyGILState_Release(gil);
		if (bOk)
		{
			value.m_snapshot_time = NowMilliseconds();
			value.m_sector.m_member_count = static_cast<int>(value.m_securities.size());
			m_sector_constituents.insert_or_assign(strSectorCode, value);
			m_sector_constituent_expiry.insert_or_assign(strSectorCode, now + std::chrono::minutes(5));
		}
		SetStatus({ bOk, bOk ? "ready" : failure });
		return bOk ? value : market::CSectorConstituents{};
	}
} // namespace provider
