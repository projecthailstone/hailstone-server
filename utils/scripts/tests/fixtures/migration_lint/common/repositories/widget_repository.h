// Fixture: the extended repository; an unqualified ReplaceMany inside it rewrites its table too.
#include "common/repositories/base/base_widget_repository.h"

class WidgetRepository: public BaseWidgetRepository {
public:
	static int Store(Database& db, const std::vector<Widget>& v)
	{
		return ReplaceMany(db, v);
	}
};

class GadgetRepository: public BaseWidgetRepository {
public:
	static std::string TableName()
	{
		return std::string("gadgets");
	}
};
