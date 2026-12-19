#include "zone/client.h"

#ifdef LUA_EQEMU
#include "common/strings.h"
#include "zone/addon_host.h"
#include "zone/event_bus.h"
#endif

// #addon: the zone's server add-ons (docs/server/addons.md "Managing add-ons").
void command_addon(Client *c, const Seperator *sep)
{
#ifndef LUA_EQEMU
	c->Message(Chat::White, "This zone is built without Lua: it runs no add-ons.");
#else
	auto* host = hs::ZoneAddons();
	if (!host) {
		c->Message(Chat::White, "The zone has not loaded its add-ons.");
		return;
	}
	const std::string sub  = Strings::ToLower(sep->arg[1]);
	const std::string name = sep->arg[2];

	if (sub.empty() || sub == "list") {
		auto status = host->Status();
		if (status.empty()) {
			c->Message(Chat::White, fmt::format("No add-ons in {}.", host->AddonsPath()).c_str());
			return;
		}
		for (const auto& s : status) {
			if (s.state == "running") {
				c->Message(Chat::White, fmt::format(
					"{} {}: running{}, caps [{}], {} handler(s), {} KiB, {} error(s)", s.name, s.version,
					s.signed_ ? ", signed" : "", Strings::Join(s.caps, ","), s.handlers, s.memory / 1024, s.errors).c_str());
			} else {
				c->Message(Chat::Yellow, fmt::format("{}: {}", s.name, s.state).c_str());
			}
		}
		return;
	}
	if (sub == "reload" || sub == "enable" || sub == "disable" || sub == "errors") {
		if (name.empty()) {
			c->Message(Chat::White, fmt::format("Usage: #addon {} [name]", sub).c_str());
			return;
		}
		std::string error;
		if (sub == "reload") {
			if (host->Reload(name, &error)) {
				c->Message(Chat::White, fmt::format("Reloaded {}.", name).c_str());
			} else {
				c->Message(Chat::Red, fmt::format("{} was not reloaded (the old version keeps running): {}", name, error).c_str());
			}
		} else if (sub == "enable") {
			if (host->Enable(name, &error)) {
				c->Message(Chat::White, fmt::format("Enabled {}.", name).c_str());
			} else {
				c->Message(Chat::Red, fmt::format("{} was not enabled: {}", name, error).c_str());
			}
		} else if (sub == "disable") {
			if (host->Disable(name, fmt::format("turned off by {}", c->GetCleanName()))) {
				c->Message(Chat::White, fmt::format("Disabled {}.", name).c_str());
			} else {
				c->Message(Chat::Red, fmt::format("{} is not running.", name).c_str());
			}
		} else {
			auto errors = host->Errors(name);
			if (errors.empty()) {
				c->Message(Chat::White, fmt::format("{} has raised no errors.", name).c_str());
			}
			for (const auto& e : errors) {
				c->Message(Chat::White, e.substr(0, 400).c_str());
			}
		}
		return;
	}
	if (sub == "set") {
		std::string error;
		if (name.empty() || !sep->arg[3][0]) {
			c->Message(Chat::White, "Usage: #addon set [name] [setting] [value]");
			return;
		}
		std::string value = sep->argplus[4];
		if (host->SetSetting(name, sep->arg[3], value, &error)) {
			c->Message(Chat::White, fmt::format("{}: {} = {}", name, sep->arg[3], value).c_str());
		} else {
			c->Message(Chat::Red, error.c_str());
		}
		return;
	}
	if (sub == "commands") {
		for (const auto& [cmd, help] : host->CommandList(c->Admin())) {
			c->Message(Chat::White, fmt::format("#{} - {}", cmd, help).c_str());
		}
		return;
	}
	if (sub == "events") {
		const auto names = hs::AllEventNames();
		c->Message(Chat::White, fmt::format("{} events; hooks and the first of each source:", names.size()).c_str());
		for (const auto& n : names) {
			if (n.find(".say") != std::string::npos || n.rfind("bot.", 0) == 0 || n.find('.') == std::string::npos ||
			    n.rfind("combat.", 0) == 0 || n.rfind("addon.", 0) == 0 || n.rfind("zone.boot", 0) == 0) {
				c->Message(Chat::White, n.c_str());
			}
		}
		return;
	}
	c->Message(Chat::White, "Usage: #addon [list|reload|enable|disable|errors|set|commands|events]");
#endif
}
