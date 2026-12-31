#pragma once
#include "../log/CLogger.h"
#include <Python.h>
#include <cmath>
#include <limits>
namespace provider
{
	class CScopedGil final
	{
	public:
		CScopedGil() : m_state(PyGILState_Ensure())
		{
		}

		~CScopedGil()
		{
			PyGILState_Release(m_state);
		}

		CScopedGil(const CScopedGil& arg) = delete;
		CScopedGil& operator=(const CScopedGil& arg) = delete;

	private:
		PyGILState_STATE m_state;
	};

	class CPyObjectGuard final
	{
	public:
		explicit CPyObjectGuard(PyObject* pObject = nullptr) : m_object(pObject)
		{
		}

		~CPyObjectGuard()
		{
			Py_XDECREF(m_object);
		}

		CPyObjectGuard(const CPyObjectGuard& arg) = delete;
		CPyObjectGuard& operator=(const CPyObjectGuard& arg) = delete;

		PyObject* Get() const
		{
			return m_object;
		}

		void Reset(PyObject* pObject = nullptr)
		{
			if (pObject != m_object)
			{
				Py_XDECREF(m_object);
				m_object = pObject;
			}
		}

	private:
		PyObject* m_object{ nullptr };
	};

	inline std::string LogPythonFailure(const char* source)
	{
		if (nullptr == PyErr_Occurred())
		{
			std::string failure = std::string(source) + " failed: empty or invalid result";
			CLogger::Write(Level::Error, "provider", failure);
			return failure;
		}
		PyObject* errorType = nullptr;
		PyObject* errorValue = nullptr;
		PyObject* errorTraceback = nullptr;
		PyErr_Fetch(&errorType, &errorValue, &errorTraceback);
		PyErr_NormalizeException(&errorType, &errorValue, &errorTraceback);
		PyObject* errorText = nullptr != errorValue ? PyObject_Str(errorValue) : nullptr;
		const char* name = nullptr != errorType ? PyExceptionClass_Name(errorType) : nullptr;
		const char* message = nullptr != errorText ? PyUnicode_AsUTF8(errorText) : nullptr;
		std::string failure = std::string(source) + " failed: " + (nullptr != name ? name : "invalid result");
		if (nullptr != message)
		{
			failure += ": ";
			failure += message;
		}
		CLogger::Write(Level::Error, "provider", failure);
		Py_XDECREF(errorText);
		Py_XDECREF(errorTraceback);
		Py_XDECREF(errorValue);
		Py_XDECREF(errorType);
		PyErr_Clear();
		return failure;
	}

	inline std::int64_t Fixed(PyObject* row, const char* name, int scale = 4, bool* available = nullptr)
	{
		if (nullptr != available)
		{
			*available = false;
		}
		PyObject* value = PyDict_GetItemString(row, name);
		if (nullptr == value)
		{
			return 0;
		}
		if ((0 == scale) && (0 != PyLong_Check(value)) && (0 == PyBool_Check(value)))
		{
			int overflow = 0;
			long long exact = PyLong_AsLongLongAndOverflow(value, &overflow);
			if ((0 == overflow) && ((-1 != exact) || (nullptr == PyErr_Occurred())))
			{
				if (nullptr != available)
				{
					*available = true;
				}
				return static_cast<std::int64_t>(exact);
			}
			PyErr_Clear();
			return 0;
		}
		PyObject* number = PyNumber_Float(value);
		if (nullptr == number)
		{
			PyErr_Clear();
			return 0;
		}
		double fValue = PyFloat_AsDouble(number);
		Py_DECREF(number);
		double scaled = fValue * std::pow(10.0, scale);
		double upperBound = static_cast<double>((std::numeric_limits<std::int64_t>::max)());
		if (!std::isfinite(scaled) || scaled < -upperBound || upperBound <= scaled)
		{
			return 0;
		}
		if (nullptr != available)
		{
			*available = true;
		}
		return static_cast<std::int64_t>(std::llround(scaled));
	}
	inline std::string String(PyObject* row, const char* name)
	{
		PyObject* value = PyDict_GetItemString(row, name);
		const char* pValue = nullptr != value ? PyUnicode_AsUTF8(value) : nullptr;
		if (nullptr == pValue)
		{
			PyErr_Clear();
			return {};
		}
		return pValue;
	}
} // namespace provider
