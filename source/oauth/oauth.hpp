#pragma once
#include <string>

#include "rapidjson/document.h"

class RJson;

namespace OAuth {
extern const char *DEVICE_CODE_URL;
extern const char *TOKEN_URL;
extern const char *REVOKE_URL;

enum class OAuthState { NOT_AUTHENTICATED, AUTHENTICATING, AUTHENTICATED, ERROR };

extern OAuthState oauth_state;
extern std::string oauth_error_message;
extern std::string device_code;
extern std::string user_code;
extern std::string verification_url;
extern int expires_in;
extern int interval;
extern std::string access_token;
extern std::string refresh_token;

extern std::string user_account_name;
extern std::string user_channel_id;
extern std::string user_photo_url;
extern std::string user_handle;
extern std::string user_subscriber_count;

void init();
void exit();
void start_device_flow();
void check_device_flow();
void refresh_access_token();
// Glasstube: refreshes the access token when it expires within 5 minutes (or `force`, after an HTTP 401); one refresh
// at a time. Returns whether the user is still signed in.
bool ensure_fresh_token(bool force = false);
void revoke_tokens();
bool is_authenticated();
std::string get_access_token();
std::string get_user_account_name();
std::string get_user_channel_id();
std::string get_user_photo_url();
std::string get_user_handle();
std::string get_user_subscriber_count();

void save_tokens();
void load_tokens();

void fetch_library_data();
// Glasstube: the result lives in the caller's `root` (was a shared static Document, overwritten by a concurrent call)
RJson fetch_browse_data(rapidjson::Document &root, const std::string &browse_id);
RJson fetch_browse_data_with_continuation(rapidjson::Document &root, const std::string &browse_id,
                                          const std::string &continuation_token);
} // namespace OAuth
