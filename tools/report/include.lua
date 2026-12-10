-- Include filter for the report (0007 criteria 5-11).
-- REPORT_DEPS receives the sorted repository paths this run included or embedded.

local deps = {}
local seen = {}

local function add_dep(path)
    if not seen[path] then
        seen[path] = true
        deps[#deps + 1] = path
    end
end

local function fail(file, reason)
    error("include.lua: " .. file .. ": " .. reason)
end

local function classes_of(el)
    if el.classes then
        return el.classes
    end
    if el.attr and el.attr.classes then
        return el.attr.classes
    end
    return {}
end

local function attributes_of(el)
    if el.attributes then
        return el.attributes
    end
    if el.attr and el.attr.attributes then
        return el.attr.attributes
    end
    return {}
end

local function is_include(block)
    if block.t ~= "CodeBlock" then
        return false
    end
    for _, class in ipairs(classes_of(block)) do
        if class == "include" then
            return true
        end
    end
    return false
end

local function normalize(path)
    local parts = {}
    for part in path:gmatch("[^/]+") do
        if part == ".." then
            if #parts == 0 then
                return nil
            end
            table.remove(parts)
        elseif part ~= "." then
            parts[#parts + 1] = part
        end
    end
    return table.concat(parts, "/")
end

local function dirname(path)
    return path:match("^(.*)/[^/]+$") or ""
end

local function join(dir, rel)
    if rel:sub(1, 1) == "/" then
        return normalize(rel:sub(2))
    end
    if dir == "" then
        return normalize(rel)
    end
    return normalize(dir .. "/" .. rel)
end

local function exists(path)
    local handle = io.open(path, "rb")
    if handle then
        handle:close()
        return true
    end
    return false
end

local function read_file(path)
    local handle = io.open(path, "rb")
    if not handle then
        return nil
    end
    local text = handle:read("a")
    handle:close()
    return text
end

local function has_nested_include(text)
    for line in (text .. "\n"):gmatch("(.-)\n") do
        if line:match("^```+ *{%.include") or line:match("^~~~+ *{%.include") then
            return true
        end
    end
    return false
end

local function has_scheme(target)
    return target:match("^%a[%w+.-]*:") ~= nil
end

local function rewrite_link(link, basedir, file)
    if has_scheme(link.target) then
        return link
    end
    local bare = link.target:gsub("#.*$", "")
    if bare == "" then
        return link
    end
    local resolved = join(basedir, bare)
    if not resolved or not exists(resolved) then
        fail(file, "missing link target " .. (resolved or bare))
    end
    local text = pandoc.utils.stringify(link.content)
    if text == bare or text == resolved then
        return pandoc.Code(resolved)
    end
    local pieces = pandoc.Inlines({})
    for _, item in ipairs(link.content) do
        pieces:insert(item)
    end
    pieces:insert(pandoc.Space())
    pieces:insert(pandoc.Code(resolved))
    return pieces
end

local function rewrite_image(img, basedir, file)
    local bare = img.src:gsub("#.*$", "")
    local resolved = join(basedir, bare)
    if not resolved or not resolved:match("%.png$") or not exists(resolved) then
        fail(file, "image must be an existing PNG (" .. bare .. ")")
    end
    add_dep(resolved)
    img.src = resolved
    return img
end

local function rewrite_tree(blocks, basedir, file)
    local doc = pandoc.Pandoc(blocks)
    doc = doc:walk({
        Link = function(link)
            return rewrite_link(link, basedir, file)
        end,
        Image = function(img)
            return rewrite_image(img, basedir, file)
        end,
    })
    return doc.blocks
end

local function drop_title(blocks)
    local out = pandoc.List()
    local dropped = false
    for _, block in ipairs(blocks) do
        if not dropped and block.t == "Header" and block.level == 1 then
            dropped = true
        else
            out:insert(block)
        end
    end
    return out
end

local function extract_section(blocks, title, file)
    local matches = {}
    for index, block in ipairs(blocks) do
        if block.t == "Header" and pandoc.utils.stringify(block) == title then
            matches[#matches + 1] = index
        end
    end
    if #matches ~= 1 then
        fail(file, 'section "' .. title .. '" matched ' .. tostring(#matches) .. " headings")
    end
    local start = matches[1]
    local level = blocks[start].level
    local out = pandoc.List()
    for index = start + 1, #blocks do
        local block = blocks[index]
        if block.t == "Header" and block.level <= level then
            break
        end
        out:insert(block)
    end
    return out
end

local function top_level(blocks)
    for _, block in ipairs(blocks) do
        if block.t == "Header" then
            return block.level
        end
    end
    return nil
end

local function shift_blocks(blocks, delta)
    if delta == 0 then
        return blocks
    end
    local doc = pandoc.Pandoc(blocks)
    doc = doc:walk({
        Header = function(header)
            local level = header.level + delta
            if level < 1 then
                level = 1
            end
            if level > 6 then
                level = 6
            end
            header.level = level
            return header
        end,
    })
    return doc.blocks
end

local function load_include(block, enclosing, source_file)
    local path = block.text:gsub("^%s+", ""):gsub("%s+$", "")
    if path == "" or path:find("%s") or path:sub(1, 1) == "/" then
        fail(source_file, "bad include path " .. path)
    end
    if path:match("(^|/)%.%.(/|$)") then
        fail(source_file, "include leaves the repository " .. path)
    end
    local norm = normalize(path)
    if not norm or not exists(norm) then
        fail(source_file, "include not found " .. path)
    end
    local text = read_file(norm)
    if not text then
        fail(source_file, "include not found " .. path)
    end
    if has_nested_include(text) then
        fail(norm, "nested include")
    end
    add_dep(norm)
    local attrs = attributes_of(block)
    local as_lang = attrs["as"]
    if as_lang and as_lang ~= "" then
        return pandoc.List({ pandoc.CodeBlock(text, pandoc.Attr("", { as_lang }, {})) })
    end
    local parsed = pandoc.read(text, "markdown")
    local blocks = parsed.blocks
    if attrs["section"] and attrs["section"] ~= "" then
        blocks = extract_section(blocks, attrs["section"], norm)
    end
    if attrs["drop-title"] == "true" then
        blocks = drop_title(blocks)
    end
    local delta = 0
    if attrs["shift"] and attrs["shift"] ~= "" then
        delta = tonumber(attrs["shift"])
        if not delta then
            fail(norm, "bad shift")
        end
    else
        local top = top_level(blocks)
        if top then
            delta = enclosing - top + 1
        end
    end
    blocks = shift_blocks(blocks, delta)
    return rewrite_tree(blocks, dirname(norm), norm)
end

local function expand(blocks, enclosing)
    local out = pandoc.List()
    for _, block in ipairs(blocks) do
        if block.t == "Header" then
            enclosing = block.level
            local rewritten = rewrite_tree(pandoc.List({ block }), "docs/report", "docs/report")
            out:insert(rewritten[1])
        elseif is_include(block) then
            local included = load_include(block, enclosing, "docs/report")
            for _, inner in ipairs(included) do
                out:insert(inner)
            end
        else
            local rewritten = rewrite_tree(pandoc.List({ block }), "docs/report", "docs/report")
            out:insert(rewritten[1])
        end
    end
    return out
end

function Pandoc(doc)
    doc.blocks = expand(doc.blocks, 0)
    local dest = os.getenv("REPORT_DEPS")
    if not dest or dest == "" then
        error("include.lua: REPORT_DEPS is not set")
    end
    table.sort(deps)
    local handle = io.open(dest, "w")
    if not handle then
        error("include.lua: cannot write " .. dest)
    end
    for _, path in ipairs(deps) do
        handle:write(path, "\n")
    end
    handle:close()
    return doc
end
