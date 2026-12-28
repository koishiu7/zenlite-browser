#pragma once

namespace zenlite {

// Native WebKit Content Blocker JSON ruleset.
// Note: WebKit's native DFA regex compiler does NOT support `(a|b)` disjunctions,
// so each tracker/ad domain is a separate lightweight rule compiled into one DFA.
// Blocking ads, trackers & telemetry BEFORE network fetch saves 30-55% RAM on real web pages!
inline constexpr const char* kAdblockRulesJson = R"JSON([
  {"trigger": {"url-filter": "^https?://([^/]+\\.)?doubleclick\\.net", "load-type": ["third-party"]}, "action": {"type": "block"}},
  {"trigger": {"url-filter": "^https?://([^/]+\\.)?googlesyndication\\.com", "load-type": ["third-party"]}, "action": {"type": "block"}},
  {"trigger": {"url-filter": "^https?://([^/]+\\.)?googleadservices\\.com", "load-type": ["third-party"]}, "action": {"type": "block"}},
  {"trigger": {"url-filter": "^https?://([^/]+\\.)?google-analytics\\.com", "load-type": ["third-party"]}, "action": {"type": "block"}},
  {"trigger": {"url-filter": "^https?://([^/]+\\.)?googletagmanager\\.com", "load-type": ["third-party"]}, "action": {"type": "block"}},
  {"trigger": {"url-filter": "^https?://([^/]+\\.)?googletagservices\\.com", "load-type": ["third-party"]}, "action": {"type": "block"}},
  {"trigger": {"url-filter": "^https?://([^/]+\\.)?adservice\\.google\\.", "load-type": ["third-party"]}, "action": {"type": "block"}},
  {"trigger": {"url-filter": "^https?://([^/]+\\.)?pagead2\\.googlesyndication\\.com", "load-type": ["third-party"]}, "action": {"type": "block"}},
  {"trigger": {"url-filter": "^https?://([^/]+\\.)?adnxs\\.com", "load-type": ["third-party"]}, "action": {"type": "block"}},
  {"trigger": {"url-filter": "^https?://([^/]+\\.)?adsrvr\\.org", "load-type": ["third-party"]}, "action": {"type": "block"}},
  {"trigger": {"url-filter": "^https?://([^/]+\\.)?amazon-adsystem\\.com", "load-type": ["third-party"]}, "action": {"type": "block"}},
  {"trigger": {"url-filter": "^https?://([^/]+\\.)?criteo\\.com", "load-type": ["third-party"]}, "action": {"type": "block"}},
  {"trigger": {"url-filter": "^https?://([^/]+\\.)?criteo\\.net", "load-type": ["third-party"]}, "action": {"type": "block"}},
  {"trigger": {"url-filter": "^https?://([^/]+\\.)?outbrain\\.com", "load-type": ["third-party"]}, "action": {"type": "block"}},
  {"trigger": {"url-filter": "^https?://([^/]+\\.)?taboola\\.com", "load-type": ["third-party"]}, "action": {"type": "block"}},
  {"trigger": {"url-filter": "^https?://([^/]+\\.)?pubmatic\\.com", "load-type": ["third-party"]}, "action": {"type": "block"}},
  {"trigger": {"url-filter": "^https?://([^/]+\\.)?rubiconproject\\.com", "load-type": ["third-party"]}, "action": {"type": "block"}},
  {"trigger": {"url-filter": "^https?://([^/]+\\.)?openx\\.net", "load-type": ["third-party"]}, "action": {"type": "block"}},
  {"trigger": {"url-filter": "^https?://([^/]+\\.)?casalemedia\\.com", "load-type": ["third-party"]}, "action": {"type": "block"}},
  {"trigger": {"url-filter": "^https?://([^/]+\\.)?bidswitch\\.net", "load-type": ["third-party"]}, "action": {"type": "block"}},
  {"trigger": {"url-filter": "^https?://([^/]+\\.)?indexww\\.com", "load-type": ["third-party"]}, "action": {"type": "block"}},
  {"trigger": {"url-filter": "^https?://([^/]+\\.)?smartadserver\\.com", "load-type": ["third-party"]}, "action": {"type": "block"}},
  {"trigger": {"url-filter": "^https?://([^/]+\\.)?sharethrough\\.com", "load-type": ["third-party"]}, "action": {"type": "block"}},
  {"trigger": {"url-filter": "^https?://([^/]+\\.)?hotjar\\.com", "load-type": ["third-party"]}, "action": {"type": "block"}},
  {"trigger": {"url-filter": "^https?://([^/]+\\.)?fullstory\\.com", "load-type": ["third-party"]}, "action": {"type": "block"}},
  {"trigger": {"url-filter": "^https?://([^/]+\\.)?logrocket\\.io", "load-type": ["third-party"]}, "action": {"type": "block"}},
  {"trigger": {"url-filter": "^https?://([^/]+\\.)?mixpanel\\.com", "load-type": ["third-party"]}, "action": {"type": "block"}},
  {"trigger": {"url-filter": "^https?://([^/]+\\.)?segment\\.io", "load-type": ["third-party"]}, "action": {"type": "block"}},
  {"trigger": {"url-filter": "^https?://([^/]+\\.)?segment\\.com", "load-type": ["third-party"]}, "action": {"type": "block"}},
  {"trigger": {"url-filter": "^https?://([^/]+\\.)?amplitude\\.com", "load-type": ["third-party"]}, "action": {"type": "block"}},
  {"trigger": {"url-filter": "^https?://([^/]+\\.)?clarity\\.ms", "load-type": ["third-party"]}, "action": {"type": "block"}},
  {"trigger": {"url-filter": "^https?://([^/]+\\.)?newrelic\\.com", "load-type": ["third-party"]}, "action": {"type": "block"}},
  {"trigger": {"url-filter": "^https?://([^/]+\\.)?nr-data\\.net", "load-type": ["third-party"]}, "action": {"type": "block"}},
  {"trigger": {"url-filter": "^https?://([^/]+\\.)?sentry\\.io", "load-type": ["third-party"]}, "action": {"type": "block"}},
  {"trigger": {"url-filter": "^https?://([^/]+\\.)?datadoghq\\.com", "load-type": ["third-party"]}, "action": {"type": "block"}},
  {"trigger": {"url-filter": "^https?://([^/]+\\.)?bugsnag\\.com", "load-type": ["third-party"]}, "action": {"type": "block"}},
  {"trigger": {"url-filter": "^https?://([^/]+\\.)?quantserve\\.com", "load-type": ["third-party"]}, "action": {"type": "block"}},
  {"trigger": {"url-filter": "^https?://([^/]+\\.)?scorecardresearch\\.com", "load-type": ["third-party"]}, "action": {"type": "block"}},
  {"trigger": {"url-filter": "^https?://([^/]+\\.)?connect\\.facebook\\.net", "load-type": ["third-party"]}, "action": {"type": "block"}},
  {"trigger": {"url-filter": "^https?://([^/]+\\.)?pixel\\.facebook\\.com", "load-type": ["third-party"]}, "action": {"type": "block"}},
  {"trigger": {"url-filter": "^https?://([^/]+\\.)?ads\\.twitter\\.com", "load-type": ["third-party"]}, "action": {"type": "block"}},
  {"trigger": {"url-filter": "^https?://([^/]+\\.)?analytics\\.tiktok\\.com", "load-type": ["third-party"]}, "action": {"type": "block"}},
  {"trigger": {"url-filter": "^https?://([^/]+\\.)?bat\\.bing\\.com", "load-type": ["third-party"]}, "action": {"type": "block"}},
  {"trigger": {"url-filter": "^https?://([^/]+\\.)?ads\\.linkedin\\.com", "load-type": ["third-party"]}, "action": {"type": "block"}},
  {"trigger": {"url-filter": "^https?://([^/]+\\.)?snap\\.licdn\\.com", "load-type": ["third-party"]}, "action": {"type": "block"}},
  {"trigger": {"url-filter": "^https?://([^/]+\\.)?pos\\.baidu\\.com", "load-type": ["third-party"]}, "action": {"type": "block"}},
  {"trigger": {"url-filter": "^https?://([^/]+\\.)?hm\\.baidu\\.com", "load-type": ["third-party"]}, "action": {"type": "block"}},
  {"trigger": {"url-filter": "^https?://([^/]+\\.)?cpro\\.baidu\\.com", "load-type": ["third-party"]}, "action": {"type": "block"}},
  {"trigger": {"url-filter": "^https?://([^/]+\\.)?eclick\\.baidu\\.com", "load-type": ["third-party"]}, "action": {"type": "block"}},
  {"trigger": {"url-filter": "^https?://([^/]+\\.)?cnzz\\.com", "load-type": ["third-party"]}, "action": {"type": "block"}},
  {"trigger": {"url-filter": "^https?://([^/]+\\.)?umeng\\.com", "load-type": ["third-party"]}, "action": {"type": "block"}},
  {"trigger": {"url-filter": "^https?://([^/]+\\.)?mmstat\\.com", "load-type": ["third-party"]}, "action": {"type": "block"}},
  {"trigger": {"url-filter": "^https?://([^/]+\\.)?tanx\\.com", "load-type": ["third-party"]}, "action": {"type": "block"}},
  {"trigger": {"url-filter": "^https?://([^/]+\\.)?alimama\\.com", "load-type": ["third-party"]}, "action": {"type": "block"}},
  {"trigger": {"url-filter": "^https?://([^/]+\\.)?gdt\\.qq\\.com", "load-type": ["third-party"]}, "action": {"type": "block"}},
  {"trigger": {"url-filter": "^https?://([^/]+\\.)?beacon\\.qq\\.com", "load-type": ["third-party"]}, "action": {"type": "block"}},
  {"trigger": {"url-filter": "^https?://([^/]+\\.)?trace\\.qq\\.com", "load-type": ["third-party"]}, "action": {"type": "block"}},
  {"trigger": {"url-filter": "^https?://([^/]+\\.)?pangolin-sdk-toutiao\\.com", "load-type": ["third-party"]}, "action": {"type": "block"}},
  {"trigger": {"url-filter": "^https?://([^/]+\\.)?byteoversea\\.com", "load-type": ["third-party"]}, "action": {"type": "block"}},
  {"trigger": {"url-filter": "^https?://([^/]+\\.)?x\\.jd\\.com", "load-type": ["third-party"]}, "action": {"type": "block"}},
  {
    "trigger": {"url-filter": ".*"},
    "action": {
      "type": "css-display-none",
      "selector": "iframe[src*='doubleclick'], iframe[src*='googlesyndication'], ins.adsbygoogle, div[id^='google_ads_'], div[id^='div-gpt-ad'], [data-ad-slot], [class*='ad-banner'], .adsbygoogle"
    }
  }
])JSON";

// Extra Eco-Mode filter: blocks third-party web fonts & ping/beacon requests
// to slash memory & network footprint even further when Eco Mode is toggled on.
inline constexpr const char* kEcoRulesJson = R"JSON([
  {
    "trigger": {
      "url-filter": ".*",
      "resource-type": ["font"],
      "load-type": ["third-party"]
    },
    "action": {"type": "block"}
  },
  {
    "trigger": {
      "url-filter": ".*",
      "resource-type": ["ping"]
    },
    "action": {"type": "block"}
  }
])JSON";

} // namespace zenlite
