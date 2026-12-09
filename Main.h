#pragma once

#include "Helper.h"
#include "IOBase.h"

// ------------------------------------------------------------------------------------------------

class Settings;

class CommandLine {
public:
	typedef std::vector<std::string> WorkList;
	enum class CLError { CL_OK, CL_MESSAGE, CL_USAGE };

	CommandLine( Settings& Settings, const std::vector<std::string>& vArgs ); // vArgs[0] is the program

	const WorkList& GetWorkList() const { return m_vWorkList; }
	CLError GetError() const { return m_eCLError; }
	const std::string& GetMessage() const { return m_sMessage; }
protected:
	void Parse( Settings& settings, const std::vector<std::string>& vArgs );

	WorkList m_vWorkList;
	CLError m_eCLError;
	std::string m_sMessage;
};

extern std::string sProgramTitle;
