#pragma once
#include "app/config.hpp"
#include "core/paths.hpp"
#include "test.hpp"

namespace sakuya::test {

inline i64 addLibrary(const std::string& name = "test") {
  return sqlRun("INSERT INTO libraries (name, created_at) VALUES (?, ?)", name, nowMs());
}

struct NewMedia {
  std::string type = "image";
  i64 size = 1;
  i64 createdAt = nowMs();
  bool liked = false;
};
/** A row only; `path` need not exist. */
inline i64 addMedia(i64 library, const std::string& path, const NewMedia& m = {}) {
  return sqlRun("INSERT INTO media (library_id, source, path, filename, type, size_bytes, created_at, liked) VALUES (?, 'folder', ?, ?, ?, ?, ?, ?)",
                library, path, basename(path), m.type, m.size, m.createdAt, m.liked);
}
/** A file holding its own name, and its row. */
inline i64 addFile(i64 library, const std::string& path, const NewMedia& m = {}) {
  makeDirs(dirname(path));
  writeFile(path, basename(path));
  return addMedia(library, path, m);
}

/** One field of each entry of a list. */
inline Json pluck(const Json& list, const char* key) {
  Json out = Json::array();
  for (const auto& item : list) out.push_back(item.at(key));
  return out;
}
inline Json sorted(Json list) {
  std::sort(list.begin(), list.end());
  return list;
}

/** For a query string. */
inline std::string encode(std::string_view text) {
  std::string out;
  for (const unsigned char c : text) {
    if (std::isalnum(c) || c == '-' || c == '_' || c == '.') out += char(c);
    else out += "%" + asciiLower(toHex(std::string(1, char(c))));
  }
  return out;
}

/** A multipart body with one file, and its Content-Type. */
inline std::pair<std::string, std::string> formWith(const std::string& field, const std::string& filename, const std::string& data,
                                                    const std::vector<std::pair<std::string, std::string>>& fields = {}) {
  const std::string mark = "----sakuyatest";
  std::string body;
  for (const auto& [name, value] : fields) body += "--" + mark + "\r\nContent-Disposition: form-data; name=\"" + name + "\"\r\n\r\n" + value + "\r\n";
  body += "--" + mark + "\r\nContent-Disposition: form-data; name=\"" + field + "\"; filename=\"" + filename +
          "\"\r\nContent-Type: application/octet-stream\r\n\r\n" + data + "\r\n--" + mark + "--\r\n";
  return {std::move(body), "multipart/form-data; boundary=" + mark};
}

}  // namespace sakuya::test
