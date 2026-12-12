-- The Multiplayer screen: the title's MULTIPLAYER entry (gamedata/menu/title_menu.json, kind "menu") opens the menu
-- "multiplayer". Without a session it is the room browser, a dense table of rooms in two tabs (INTERNET: the master
-- server's rooms, the page "multiplayer"; LAN: the local network's, "multiplayer.lan") with a filter line and the
-- buttons Create, Connect, Refresh, Settings and Back; in a session both pages are the lobby. Its other pages:
-- multiplayer.room (a room's details over the browser, Join / Cancel), multiplayer.connect (by invitation code or by
-- address), multiplayer.create and multiplayer.settings. multiplayer.pause is the session's pause menu over the running
-- game (src/features/coop/coop_pause.cpp opens it). Every call goes through sh.coop (docs/coop/api.md); a page is
-- defined again whenever what it shows changes. Texts: gamedata/text/<lang>/coop_menu.json.

local ID = "multiplayer"
local LAN = ID .. ".lan"
-- Drawn under these screens instead of the title's picture (sh.menu.define's background): stills of the movies, one a
-- screen, on the right of the window and fading into the black.
local function still(movie, frame, left, right, mirror, brightness)
    return {
        movie = movie, frame = frame, align = "right", crop = { left, 0.0, right, 1.0 }, mirror = mirror,
        fade = 0.35, fade_y = 0.12, brightness = brightness or 0.55,
    }
end
-- The browser and the lobby are tables over the whole width, so their pictures are darker.
local BACKGROUND = still("C1_20670", 195, 0.0, 0.75, false, 0.32)  -- the browser: Harry, his wife and the baby
local CREATE_BACKGROUND = still("C1_20670", 765, 0.0, 0.72)   -- Cybil
local SETTINGS_BACKGROUND = still("C1_20670", 1665, 0.15, 0.85)  -- Alessa
-- The same under the rows of Settings, which span the window (wide): its labels and values need the width.
local SETTINGS_WIDE_BACKGROUND = still("C1_20670", 1665, 0.15, 0.85, false, 0.32)
local LOBBY_BACKGROUND = still("M1_03500", 294, 0.25, 1.0, true, 0.25)  -- Harry by the jeep, in the fog
local MAX_NAME = 32       -- a room's name (the master keeps 32 characters)
local MAX_NICKNAME = 20   -- the nickname (the game cleans it to as many)
local MAX_PASSWORD = 64
local MANY_PLAYERS = 4    -- more than this is allowed and warned about

local shown_key  -- what the root pages showed when they were last defined
local shown_stage  -- "browser", "mods" or "session": which root page was defined last
local message    -- the answer of the last action on the root page: {key, detail}
local browse = { source = "internet", query = "" }
local sort = { column = "ping", down = false }  -- the table's order: a column of COLUMNS, descending or not
local chosen     -- the room of the browser the room dialog shows
local room_message, connect_message, create_message, settings_message

-- Create's choices, kept while the screen is open (and across the load screen that picks a save).
local create = { name = "", public = true, password = "", max = 4, relay = "auto", story = "", difficulty = 0 }
-- Connect: by invitation code (through the master server) or by the host's address (directly, no code).
local connect = { by = "code", code = "", address = "", password = "", asks_password = false }

-- A note wraps into as many lines as it needs: a long translation is never cut.
local function note(label, args, more)
    local row = { kind = "info", small = true, label = label, args = args, cut = "wrap" }
    for k, v in pairs(more or {}) do
        row[k] = v
    end
    return row
end

-- "ui.coop.error.host_left|closed" -> the text key and its detail.
local function split_error(e)
    local bar = string.find(e, "|", 1, true)
    if bar then
        return string.sub(e, 1, bar - 1), string.sub(e, bar + 1)
    end
    return e, ""
end

-- An action's answer as a message: a text key the game gave (with its detail), else "Failed: <why>".
local function answer_of(ok, err)
    if ok then return nil end
    local text = tostring(err or "")
    if string.sub(text, 1, 3) == "ui." then
        local key, detail = split_error(text)
        return { key, detail }
    end
    return { "ui.coop.failed", text }
end

local function message_rows(rows, m)
    if m then
        rows[#rows + 1] = note(m[1], { error = m[2] }, { id = "message", value_tone = "warning" })
    end
end

local BACK = { id = "back", label = "ui.coop.nav.back", help = "ui.coop.nav.back.help", back = true }
local CANCEL = { id = "cancel", label = "ui.coop.nav.cancel", help = "ui.coop.nav.back.help", back = true }

local function difficulty_choices()
    return {
        { value = "-1", label = "ui.coop.difficulty.easy" },
        { value = "0", label = "ui.coop.difficulty.normal" },
        { value = "1", label = "ui.coop.difficulty.hard" },
    }
end

local function difficulty_key(d)
    return ({ [-1] = "ui.coop.difficulty.easy", [0] = "ui.coop.difficulty.normal",
              [1] = "ui.coop.difficulty.hard" })[tonumber(d) or 0] or "ui.coop.difficulty.normal"
end

local function story_title(id)
    if id == nil or id == "" then return "ui.title.main_story" end
    for _, s in ipairs(sh.coop.stories()) do
        if s.id == id then return s.title end
    end
    return id
end

-- "silenthill:Cafe" -> "Cafe": the base game's own maps read without the prefix.
local function map_text(map)
    return (string.gsub(map or "", "^silenthill:", ""))
end

-- 1536 -> "1.5 KB": the sizes of the host's mods.
local function size_text(bytes)
    if bytes < 1024 then
        return tostring(bytes) .. " B"
    elseif bytes < 1024 * 1024 then
        return string.format("%.1f KB", bytes / 1024)
    elseif bytes < 1024 * 1024 * 1024 then
        return string.format("%.1f MB", bytes / (1024 * 1024))
    end
    return string.format("%.2f GB", bytes / (1024 * 1024 * 1024))
end

local function percent(st)
    if st.mods_bytes <= 0 then return 0 end
    return st.mods_received * 100 // st.mods_bytes
end

local rebuild, define_room, define_create, define_connect, define_settings, define_pause

-- Whether a master server is set (the build's own, or one in Settings; "off" is none).
local function has_master()
    local url = sh.coop.setting("master_url")
    if url == "off" then return false end
    return url ~= "" or sh.coop.setting("default_master_url") ~= ""
end

-- ---- the browser ---------------------------------------------------------------------------------------------------

-- The table's columns in order: the padlock and the players stand left of the room's name, the rest at the right edge
-- (widths in menu units; negative: left out together where the window is too narrow, as at 4:3).
local COLUMNS = {
    { id = "lock", caption = "@lock", width = 10 },
    { id = "players", caption = "ui.coop.browser.col.players", width = 60 },
    { id = "name", caption = "ui.coop.browser.col.name" },
    { id = "map", caption = "ui.coop.browser.col.map", width = 68 },
    { id = "mods", caption = "ui.coop.browser.col.mods", width = 52 },
    { id = "version", caption = "ui.coop.browser.col.version", width = -46 },
    { id = "ping", caption = "ui.coop.browser.col.ping", width = 56 },
}
local CELLS_BEFORE = 2
local CELL_WIDTHS = {}
for _, c in ipairs(COLUMNS) do
    if c.width then CELL_WIDTHS[#CELL_WIDTHS + 1] = c.width end
end
-- The column on_cell names: 0 the label's (the name), i the cell i - 1.
local CELL_COLUMN = {}
do
    local i = 0
    for _, c in ipairs(COLUMNS) do
        if c.width then
            i = i + 1
            CELL_COLUMN[i] = c.id
        else
            CELL_COLUMN[0] = c.id
        end
    end
end

local function own_version()
    return sh.coop.setting("version")
end

local function other_version(g)
    return g.version ~= "" and g.version ~= own_version()
end

local function where_text(g)
    if g.started then
        return g.map ~= "" and map_text(g.map) or "ui.coop.browser.in_game"
    end
    return "ui.coop.browser.waiting"
end

local function room_cells(g)
    local ping = (g.ping_ms or -1) >= 0 and tostring(g.ping_ms) or "-"
    local version = g.version ~= "" and g.version or "-"
    if other_version(g) then version = "@dim:" .. version end
    return { g.locked and "@lock" or "", g.players .. "/" .. g.max_players, where_text(g),
             #(g.mods or {}) > 0 and "@check" or "", version, ping }
end

-- The order of the rooms: by the column chosen, the name breaking ties.
local function sort_key(g, column)
    if column == "lock" then return g.locked and 1 or 0 end
    if column == "players" then return g.players end
    if column == "map" then return string.lower(g.started and map_text(g.map) or "") end
    if column == "mods" then return #(g.mods or {}) end
    if column == "version" then return g.version or "" end
    if column == "ping" then return (g.ping_ms or -1) >= 0 and g.ping_ms or 100000 end
    return string.lower(g.name or "")
end

local function sorted_games()
    local games = {}
    for i, g in ipairs(sh.coop.games()) do
        g.order = i
        games[#games + 1] = g
    end
    table.sort(games, function(a, b)
        local ka, kb = sort_key(a, sort.column), sort_key(b, sort.column)
        if ka ~= kb then
            if sort.down then return ka > kb end
            return ka < kb
        end
        local na, nb = string.lower(a.name or ""), string.lower(b.name or "")
        if na ~= nb then return na < nb end
        return a.order < b.order
    end)
    return games
end

local function set_sort(column)
    if sort.column == column then
        sort.down = not sort.down
    else
        sort.column = column
        -- Players and mods read best from the most, the rest from the least.
        sort.down = column == "players" or column == "mods"
    end
    rebuild()
end

-- The caption row: a click or tap on a column sorts by it (again: the other way round); it is no stop of the cursor.
local function header_row()
    local cells = {}
    local label = "ui.coop.browser.col.name"
    for _, c in ipairs(COLUMNS) do
        local mark = ""
        if c.id == sort.column then mark = sort.down and "@down" or "@up" end
        if c.width then
            cells[#cells + 1] = c.caption .. (c.caption == "@lock" and "" or mark)
        else
            label = c.caption .. mark
        end
    end
    return {
        kind = "header", id = "columns", label = label,
        cells = cells, cell_widths = CELL_WIDTHS, cells_before = CELLS_BEFORE,
        on_cell = function(i) set_sort(CELL_COLUMN[i] or "name") end,
    }
end

local function open_room(g)
    chosen = g
    room_message = nil
    define_room()
    sh.menu.enter(ID .. ".room")
end

local function browser_rows(st, rows, source)
    local b = sh.coop.browser()
    -- A start with a session's mods says so above the search and the table, never among the rooms.
    if st.session_mods then
        rows[#rows + 1] = note("ui.coop.session_mods")
        rows[#rows + 1] = {
            kind = "action", id = "restart_own", label = "ui.coop.restart_own", help = "ui.coop.restart_own.help",
            activate = function()
                message = answer_of(sh.mods.restart())
                rebuild()
            end,
        }
    end
    rows[#rows + 1] = {
        kind = "text", id = "filter", label = "ui.coop.browser.filter", help = "ui.coop.browser.search.help",
        placeholder = "ui.coop.browser.search.placeholder", max_length = MAX_NAME,
        get = function() return browse.query end,
        on_edit = function(line)
            browse.query = line
            sh.coop.browse(source, browse.query)
        end,
        set = function(line)
            browse.query = line
            sh.coop.browse(source, browse.query)
            rebuild()
        end,
    }
    rows[#rows + 1] = header_row()
    -- What went wrong, in the table's place: the master server out of reach (in red, with what to do), a join that
    -- failed, the local network's port taken.
    if st.error ~= "" then
        local key, detail = split_error(st.error)
        rows[#rows + 1] = note(key, { error = detail }, { id = "error", value_tone = "warning" })
    end
    message_rows(rows, message)
    local listed = b.source == source
    local refusal, refusal_detail = split_error(b.error or "")
    if source == "internet" and listed and b.state == "failed" and string.sub(refusal, 1, 3) == "ui." then
        -- The master refused the connection with a reason of its own (too many from this address).
        rows[#rows + 1] = note(refusal, { error = refusal_detail }, { id = "unreachable", value_tone = "warning" })
    elseif source == "internet" and listed and b.state == "failed" then
        rows[#rows + 1] = note("ui.coop.browser.unreachable", { error = b.error },
                               { id = "unreachable", value_tone = "warning" })
    elseif source == "internet" and listed and b.state == "no_master" then
        rows[#rows + 1] = note("ui.coop.browser.no_master", nil, { id = "no_master" })
    elseif source == "lan" and listed and not b.lan_ok then
        rows[#rows + 1] = note("ui.coop.browser.lan_failed", { error = b.error },
                               { id = "lan_failed", value_tone = "warning" })
    elseif not listed or b.state == "connecting" then
        rows[#rows + 1] = note("ui.coop.browser.connecting", nil, { id = "connecting" })
    end
    local games = listed and sorted_games() or {}
    for i, g in ipairs(games) do
        local other = other_version(g)
        local help = "ui.coop.browser.room.help"
        if other then
            help = "ui.coop.browser.other_version"
        elseif g.full then
            help = "ui.coop.browser.full"
        else
            for _, m in ipairs(g.mods or {}) do
                if not m.have then help = "ui.coop.browser.room.help.mods" end
            end
        end
        rows[#rows + 1] = {
            kind = "action", id = "room." .. i, label = g.name ~= "" and g.name or "?", help = help,
            cells = room_cells(g), cell_widths = CELL_WIDTHS, cells_before = CELLS_BEFORE,
            enabled = not other,
            activate = function() open_room(g) end,
        }
    end
    if listed and #games == 0 and (b.state == "ready" or source == "lan") and (source ~= "lan" or b.lan_ok) then
        rows[#rows + 1] = note(source == "lan" and "ui.coop.browser.none_lan" or "ui.coop.browser.none",
                               nil, { id = "none" })
    end
end

-- The browser's buttons, in the order of a server browser's: what to do first, Back last.
local function browser_buttons(source)
    return {
        {
            id = "create", label = "ui.coop.browser.create", help = "ui.coop.browser.create.help",
            activate = function()
                create_message = nil
                define_create()
                sh.menu.enter(ID .. ".create")
            end,
        },
        {
            id = "connect", label = "ui.coop.browser.connect", help = "ui.coop.browser.connect.help",
            activate = function()
                connect_message = nil
                connect.asks_password = false
                define_connect()
                sh.menu.enter(ID .. ".connect")
            end,
        },
        {
            id = "refresh", label = "ui.coop.browser.refresh", help = "ui.coop.browser.refresh.help",
            activate = function()
                message = nil
                -- Why an old session ended is not news on a new list.
                sh.coop.clear_error()
                sh.coop.browse(source, browse.query)
                sh.coop.measure_relays()
                rebuild()
            end,
        },
        {
            id = "settings", label = "ui.coop.browser.settings", help = "ui.coop.browser.settings.help",
            activate = function()
                settings_message = nil
                define_settings()
                sh.menu.enter(ID .. ".settings")
            end,
        },
        BACK,
    }
end

-- ---- a room's details: a dialog over the browser -------------------------------------------------------------------

local room_secret = ""

local function join_chosen()
    local g = chosen
    if g == nil then return end
    local ok, err = sh.coop.join_room(g.target, g.locked and room_secret or "")
    room_message = answer_of(ok, err)
    if ok then
        room_secret = ""
        sh.menu.back()
    else
        define_room()
    end
end

define_room = function()
    local g = chosen
    local rows = {}
    if g == nil then
        sh.menu.define{ id = ID .. ".room", title = "ui.coop.title", dialog = true, rows = {}, buttons = { CANCEL } }
        return
    end
    local function line(id, label, text)
        rows[#rows + 1] = { kind = "info", id = id, label = label, text = text }
    end
    message_rows(rows, room_message)
    -- The map tells the state too: in the lobby there is none yet, a game in progress names where the host is.
    line("map", "ui.coop.room.map", g.map ~= "" and map_text(g.map) or
        (g.started and "ui.coop.browser.in_game" or "ui.coop.room.map.lobby"))
    line("players", "ui.coop.room.players", g.players .. "/" .. g.max_players)
    -- One row a player: "name (character)", the character by its name in the game.
    local labels = {}
    for _, c in ipairs(sh.coop.characters()) do
        labels[c.id] = c.label
    end
    for i, p in ipairs(g.roster or {}) do
        local character = labels[p.character] or map_text(p.character)
        rows[#rows + 1] = note("ui.coop.room.player", { name = p.name, character = character }, { id = "player." .. i })
    end
    if g.where ~= "lan" then
        line("story", "ui.coop.story", story_title(g.story))
        line("difficulty", "ui.coop.difficulty", difficulty_key(g.difficulty))
    end
    if #(g.mods or {}) == 0 then
        if g.where ~= "lan" then line("mods", "ui.coop.room.mods", "ui.coop.room.no_mods") end
    else
        for i, m in ipairs(g.mods) do
            rows[#rows + 1] = note(m.have and "ui.coop.room.mod.have" or "ui.coop.room.mod.missing",
                                   { id = m.id, version = m.version }, { id = "mod." .. i })
        end
    end
    line("version", "ui.coop.room.version", g.version ~= "" and g.version or "-")
    if g.where == "lan" then
        line("path", "ui.coop.room.path", "ui.coop.browser.lan")
    else
        local relay = g.relay_name ~= "" and g.relay_name or
            ((g.relay == "auto" or g.relay == "") and "ui.coop.relay.auto" or g.relay)
        line("relay", "ui.coop.relay", relay)
    end
    -- The password is asked only when the room has one: after what the room is, just above Join.
    if g.locked then
        rows[#rows + 1] = {
            kind = "text", id = "secret", label = "ui.coop.room.password", help = "ui.coop.room.password.help",
            secret = true, max_length = MAX_PASSWORD,
            get = function() return room_secret end,
            set = function(v) room_secret = v end,
        }
    end
    sh.menu.define{
        id = ID .. ".room", title = g.name ~= "" and g.name or "ui.coop.title", dialog = true, rows = rows,
        buttons = {
            CANCEL,
            {
                id = "join", label = "ui.coop.room.join", help = "ui.coop.room.join.help",
                enabled = function() return not g.full and not other_version(g) end,
                activate = join_chosen,
            },
        },
        on_open = function() room_secret = "" end,
    }
end

-- ---- Connect -------------------------------------------------------------------------------------------------------

local function connect_now()
    local ok, err
    if connect.by == "address" then
        ok, err = sh.coop.join_address(connect.address, connect.password)
    else
        ok, err = sh.coop.join_code(connect.code)
    end
    connect_message = answer_of(ok, err)
    if ok then
        connect.pending = connect.by == "address"
        sh.menu.back()
    else
        define_connect()
    end
end

define_connect = function()
    local rows = {}
    rows[#rows + 1] = {
        -- Its help says what the chosen way does: in the help, not in a note, the dialog keeps room on small screens.
        kind = "choice", id = "by", label = "ui.coop.connect.by",
        help = connect.by == "address" and "ui.coop.connect.address.note" or "ui.coop.connect.code.note",
        choices = {
            { value = "code", label = "ui.coop.connect.by_code" },
            { value = "address", label = "ui.coop.connect.by_address" },
        },
        get = function() return connect.by end,
        set = function(v)
            connect.by = v
            connect_message = nil
            define_connect()
        end,
    }
    if connect.by == "address" then
        rows[#rows + 1] = {
            kind = "text", id = "address", label = "ui.coop.connect.address", help = "ui.coop.connect.address.help",
            placeholder = "192.168.1.5:37017", max_length = 96,
            get = function() return connect.address end,
            set = function(v)
                if v ~= connect.address then connect.asks_password = false end
                connect.address = v
            end,
        }
        -- Asked once the host said its room has one (or the player typed one before).
        if connect.asks_password or connect.password ~= "" then
            rows[#rows + 1] = {
                kind = "text", id = "password", label = "ui.coop.room.password", help = "ui.coop.room.password.help",
                secret = true, max_length = MAX_PASSWORD,
                get = function() return connect.password end,
                set = function(v) connect.password = v end,
            }
        end
    else
        rows[#rows + 1] = {
            kind = "text", id = "code", label = "ui.coop.connect.code", help = "ui.coop.connect.code.help",
            placeholder = "ABCD-EFGH", max_length = 9,
            get = function() return connect.code end,
            set = function(v) connect.code = string.upper(v) end,
        }
        if not has_master() then
            rows[#rows + 1] = note("ui.coop.connect.no_master", nil, { id = "how", value_tone = "warning" })
        end
    end
    message_rows(rows, connect_message)
    sh.menu.define{
        id = ID .. ".connect", title = "ui.coop.connect.title", dialog = true, rows = rows,
        buttons = {
            CANCEL,
            { id = "go", label = "ui.coop.connect.go", help = "ui.coop.connect.go.help", activate = connect_now },
        },
        -- Whether a master server is set may have changed since the dialog was last built.
        on_open = function() define_connect() end,
    }
end

-- ---- Create --------------------------------------------------------------------------------------------------------

local function relay_choices()
    -- Every session gets the relays' TURN for players behind a strict NAT; the choice only says which one first.
    local choices = { { value = "auto", label = "ui.coop.relay.auto" } }
    for _, r in ipairs(sh.coop.relays()) do
        local ping = r.ping_ms >= 0 and (r.ping_ms .. " ms") or (r.measuring and "..." or "-")
        choices[#choices + 1] = { value = r.id, label = r.name .. " (" .. ping .. ")" }
    end
    return choices
end

local function create_now(listed)
    local ok, err = sh.coop.host_room{
        name = create.name, public = listed, password = listed and create.password or "",
        max_players = create.max, relay = create.relay, story = create.story,
        difficulty = create.difficulty, save = sh.coop.picked_save(),
    }
    create_message = answer_of(ok, err)
    if ok then
        sh.coop.clear_picked_save()
        create.password = ""
        sh.menu.back()
    else
        define_create()
    end
end

define_create = function()
    -- The name the host gave his last room is offered again, also when he renamed it in the lobby since, unless
    -- something else was typed here.
    local remembered = sh.coop.setting("room_name")
    if remembered ~= create.remembered then
        if create.name == "" or create.name == create.remembered then create.name = remembered end
        create.remembered = remembered
    end
    local master = has_master()
    -- Without a master server a room can only be private; the choice is kept for when one is set.
    local listed = master and create.public
    local rows = {}
    rows[#rows + 1] = {
        kind = "text", id = "name", label = "ui.coop.create.name", help = "ui.coop.create.name.help",
        placeholder = sh.coop.nickname(), max_length = MAX_NAME,
        get = function() return create.name end,
        set = function(v) create.name = v end,
    }
    -- What the type chosen means is the row's help line, not a paragraph between the rows.
    rows[#rows + 1] = {
        kind = "choice", id = "type", label = "ui.coop.create.type",
        help = listed and "ui.coop.create.public.note" or
            (master and "ui.coop.create.private.note" or "ui.coop.create.direct.note"),
        choices = {
            { value = "public", label = "ui.coop.create.public" },
            { value = "private", label = "ui.coop.create.private" },
        },
        enabled = function() return master end,
        get = function() return listed and "public" or "private" end,
        set = function(v)
            create.public = v == "public"
            define_create()
        end,
    }
    if listed then
        rows[#rows + 1] = {
            kind = "text", id = "password", label = "ui.coop.create.password", help = "ui.coop.create.password.help",
            placeholder = "ui.coop.create.password.none", secret = true, max_length = MAX_PASSWORD,
            get = function() return create.password end,
            set = function(v) create.password = v end,
        }
    end
    rows[#rows + 1] = {
        kind = "number", id = "max", label = "ui.coop.create.max", help = "ui.coop.create.max.help",
        min = 2, max = 16, step = 1,
        get = function() return create.max end,
        set = function(v)
            local before = create.max > MANY_PLAYERS
            create.max = math.floor(v)
            if (create.max > MANY_PLAYERS) ~= before then define_create() end
        end,
    }
    if create.max > MANY_PLAYERS then
        rows[#rows + 1] = note("ui.coop.create.many", { max = MANY_PLAYERS },
            { id = "many", value_tone = "warning", half = true })
    end
    if master then
        rows[#rows + 1] = {
            kind = "choice", id = "relay", label = "ui.coop.relay", help = "ui.coop.relay.help",
            list = relay_choices,
            get = function() return create.relay end,
            set = function(v) create.relay = v end,
        }
    end
    -- The base story or one of the active mods' stories; with no story mod the base one is the only choice.
    local stories = { { value = "", label = "ui.title.main_story" } }
    for _, s in ipairs(sh.coop.stories()) do
        stories[#stories + 1] = { value = s.id, label = s.title }
    end
    rows[#rows + 1] = {
        kind = "choice", id = "story", label = "ui.coop.story", help = "ui.coop.create.story.help", choices = stories,
        get = function() return create.story end,
        set = function(v) create.story = v end,
    }
    rows[#rows + 1] = {
        kind = "choice", id = "difficulty", label = "ui.coop.difficulty", choices = difficulty_choices(),
        get = function() return tostring(create.difficulty) end,
        set = function(v) create.difficulty = tonumber(v) end,
    }
    -- Saved game opens the game's own load screen; the save picked there comes back here.
    rows[#rows + 1] = {
        kind = "choice", id = "begin", label = "ui.coop.begin", help = "ui.coop.begin.help",
        choices = {
            { value = "new", label = "ui.coop.begin.new" },
            { value = "saved", label = "ui.coop.begin.saved" },
        },
        get = function() return sh.coop.picked_save() ~= "" and "saved" or "new" end,
        set = function(v)
            if v == "saved" then
                local ok, err = sh.coop.pick_save()
                create_message = answer_of(ok, err)
                create.picking = ok
            else
                sh.coop.clear_picked_save()
                define_create()
            end
        end,
    }
    if sh.coop.picked_save() ~= "" then
        rows[#rows + 1] = note("ui.coop.begin.picked", { number = sh.coop.picked_save() }, { id = "picked" })
        rows[#rows + 1] = {
            kind = "action", id = "repick", label = "ui.coop.begin.repick", help = "ui.coop.begin.help",
            activate = function()
                local ok, err = sh.coop.pick_save()
                create_message = answer_of(ok, err)
                create.picking = ok
            end,
        }
    end
    message_rows(rows, create_message)
    sh.menu.define{
        id = ID .. ".create", title = "ui.coop.create.title", background = CREATE_BACKGROUND, rows = rows,
        buttons = {
            BACK,
            {
                id = "go", label = "ui.coop.create.go", help = "ui.coop.create.go.help",
                activate = function() create_now(listed) end,
            },
        },
        on_open = function()
            sh.coop.measure_relays()
            define_create()
            -- Back from the load screen: the cursor returns to the row that opened it.
            if create.picking then
                create.picking = false
                sh.menu.focus(ID .. ".create", "begin")
            end
        end,
    }
end

-- ---- Settings ------------------------------------------------------------------------------------------------------

local function setting_row(key)
    return {
        kind = "setting", id = key, label = "ui.options." .. key, help = "ui.options." .. key .. ".help",
        native = "setting." .. key,
    }
end

-- The microphone test: its level now, on the scale of the threshold row under it; the level reads as is while voice
-- activation would send, in the accent colour below the threshold. Reading it keeps the microphone open.
local function meter_row()
    local row = setting_row("coop_voice_meter")
    row.value_tone = function()
        local m = sh.coop.mic_level()
        if m.state ~= "ok" then return "dim" end
        return m.open and "normal" or "accent"
    end
    return row
end

-- The microphone's rows, the same on Multiplayer > Settings, Options > Audio and the session's Voice Chat page.
local function voice_rows(rows, visible_if)
    local group = {
        { kind = "header", id = "group.voice", label = "ui.options.group.voice_chat" },
        setting_row("coop_voice"),
        setting_row("coop_voice_device"),
        meter_row(),
        setting_row("coop_voice_threshold"),
    }
    for _, row in ipairs(group) do
        row.visible_if = visible_if
        rows[#rows + 1] = row
    end
    return rows
end

-- The nickname: the same row on Multiplayer > Settings and Options > Interface. In a session the others see a new
-- one at once (the session's rename).
local function nickname_row(stored)
    return {
        kind = "text", id = "nickname", label = "ui.coop.settings.nickname", help = "ui.coop.settings.nickname.help",
        placeholder = sh.coop.nickname(), max_length = MAX_NICKNAME,
        get = function() return sh.coop.setting("nickname") end,
        set = function(v)
            local ok, err = sh.coop.set_setting("nickname", v)
            if stored then stored(ok, err) end
        end,
    }
end

define_settings = function()
    local rows = {}
    local function stored(ok, err)
        settings_message = answer_of(ok, err)
        define_settings()
    end
    rows[#rows + 1] = nickname_row(stored)
    voice_rows(rows)
    rows[#rows + 1] = { kind = "header", id = "group.network", label = "ui.coop.settings.network" }
    rows[#rows + 1] = {
        kind = "text", id = "master_url", label = "ui.coop.settings.master", help = "ui.coop.settings.master.help",
        placeholder = sh.coop.setting("default_master_url") ~= "" and sh.coop.setting("default_master_url") or
            "ui.coop.settings.master.none",
        max_length = 200, cut = "end",
        get = function() return sh.coop.setting("master_url") end,
        set = function(v) stored(sh.coop.set_setting("master_url", v)) end,
    }
    rows[#rows + 1] = {
        kind = "toggle", id = "relay_only", label = "ui.coop.settings.relay_only",
        help = "ui.coop.settings.relay_only.help",
        get = function() return sh.coop.setting("relay_only") == "1" end,
        set = function(on) stored(sh.coop.set_setting("relay_only", on and "1" or "0")) end,
    }
    rows[#rows + 1] = {
        kind = "text", id = "port", label = "ui.coop.settings.port", help = "ui.coop.settings.port.help",
        max_length = 5,
        get = function() return sh.coop.setting("port") end,
        set = function(v) stored(sh.coop.set_setting("port", v)) end,
    }
    message_rows(rows, settings_message)
    sh.menu.define{
        id = ID .. ".settings", title = "ui.coop.settings.title", background = SETTINGS_WIDE_BACKGROUND,
        buttons = { BACK }, rows = rows, wide = true,
    }
end

-- ---- the chat window ---------------------------------------------------------------------------------------------

-- The chat window (the lobby's Chat button, the session's pause menu): the longest line (net::kChatMax).
local CHAT = ID .. ".chat"
local CHAT_MAX = 120
local chat_seen = 0  -- the lines of sh.coop.chat() the player saw in the chat window
local chat_shown     -- what the window showed when it was last defined
local chat_message

local function chat_key()
    local lines = sh.coop.chat()
    return #lines .. "/" .. (lines[#lines] and lines[#lines].text or "") .. "/" ..
        (chat_message and chat_message[1] or "")
end

-- Whether lines came since the window was last open: the Chat button blinks until it is opened.
local function chat_unread()
    return #sh.coop.chat() > chat_seen
end

local define_chat
define_chat = function()
    chat_shown = chat_key()
    local lines = sh.coop.chat()
    chat_seen = #lines
    local rows = {}
    if #lines == 0 then rows[#rows + 1] = note("ui.coop.chat.empty") end
    -- Every line kept, the newest last; the list scrolls and the line to type stays the last row.
    for i, l in ipairs(lines) do
        rows[#rows + 1] = { kind = "info", id = "line." .. i, label = l.name .. ": " .. l.text, cut = "wrap" }
    end
    message_rows(rows, chat_message)
    rows[#rows + 1] = {
        kind = "text", id = "say", label = "ui.coop.lobby.say", help = "ui.coop.lobby.say.help",
        placeholder = "ui.coop.lobby.say.placeholder", max_length = CHAT_MAX,
        get = function() return "" end,
        set = function(v)
            if v ~= "" then
                chat_message = answer_of(sh.coop.say(v))
                define_chat()
                sh.menu.focus(CHAT, "say")
            end
        end,
    }
    sh.menu.define{
        id = CHAT, title = "ui.coop.lobby.chat", dialog = true, rows = rows,
        buttons = { { id = "close", label = "ui.coop.chat.close", help = "ui.coop.chat.close.help", back = true } },
        on_open = function()
            chat_message = nil
            define_chat()
            sh.menu.focus(CHAT, "say")
        end,
        on_update = function()
            if chat_key() ~= chat_shown then
                define_chat()
                sh.menu.focus(CHAT, "say")
            end
        end,
    }
end

-- ---- the session's pause menu -------------------------------------------------------------------------------------

-- Opened over the running game by the pause button (the game goes on): the single player's pause menu in look and
-- order (src/features/coop/coop_pause.cpp draws it so). The host has Lobby Settings before Options, where every other
-- player's voice and the microphone are (Options > Voice Chat, shown while a game is played).
local PAUSE = ID .. ".pause"
local VOICES = ID .. ".voices"
local pause_shown, voices_shown
-- A voice from silent to twice as loud, in steps of a tenth.
local VOLUMES = {}
for v = 0, 200, 10 do
    VOLUMES[#VOLUMES + 1] = { value = tostring(v), label = v .. "%" }
end

local function pause_key()
    return tostring(sh.coop.lobby_closed()) .. "|" .. tostring(sh.coop.status().host)
end

local function voices_key()
    local parts = {}
    for _, v in ipairs(sh.coop.voices()) do
        parts[#parts + 1] = v.index .. "/" .. v.name .. "/" .. tostring(v.muted) .. "/" .. tostring(v.talking)
    end
    return table.concat(parts, "|")
end

local define_voices

define_pause = function()
    pause_shown = pause_key()
    local rows = {
        { id = "continue", label = "ui.pause.continue", back = true },
        -- The reference shows keys and pad buttons: a phone or tablet plays with its on-screen controls.
        { id = "controls", label = "ui.pause.controls", native = "coop.pause.controls", mobile = false },
        -- The chat window, so that a pad without a chat button (pad_coop_chat is unbound by default) can talk too.
        {
            id = "chat", label = "ui.coop.pause.chat",
            activate = function()
                define_chat()
                sh.menu.enter(CHAT)
            end,
        },
    }
    if sh.coop.status().host then
        rows[#rows + 1] = {
            kind = "submenu", id = "lobby", label = "ui.coop.pause.lobby_settings", submenu = ID .. ".lobby_settings",
        }
    end
    rows[#rows + 1] = { id = "option", label = "ui.pause.option", native = "coop.pause.option" }
    rows[#rows + 1] = {
        id = "leave", label = "ui.coop.pause.leave", confirm = "ui.coop.pause.leave_confirm",
        activate = function() sh.coop.leave() end,
    }
    sh.menu.define{
        id = PAUSE, title = "ui.coop.pause.title", rows = rows,
        on_open = function() define_pause() end,
        -- The host may change while it is open (the old one left): the rows of now.
        on_update = function()
            if pause_key() ~= pause_shown then define_pause() end
        end,
    }
end

-- Options > Voice Chat in a game: every other player's volume and mute, kept by his name for the next games
-- (coop_voice.cpp), and the microphone.
define_voices = function()
    voices_shown = voices_key()
    local rows = {}
    local voices = sh.coop.voices()
    if #voices == 0 then rows[#rows + 1] = note("ui.coop.pause.nobody", nil, { id = "nobody" }) end
    for _, v in ipairs(voices) do
        local name = v.name
        local function current()
            for _, now in ipairs(sh.coop.voices()) do
                if now.name == name then return now end
            end
            return v
        end
        rows[#rows + 1] = {
            kind = "choice", id = "voice." .. v.index, help = "ui.coop.pause.voice.help",
            label = v.talking and "ui.coop.pause.voice.talking" or "ui.coop.pause.voice", args = { name = name },
            choices = VOLUMES,
            get = function() return tostring(current().volume // 10 * 10) end,
            set = function(x) sh.coop.set_voice(name, tonumber(x), current().muted) end,
        }
        rows[#rows + 1] = {
            kind = "toggle", id = "mute." .. v.index, label = "ui.coop.pause.mute_name", args = { name = name },
            help = "ui.coop.pause.mute.help",
            get = function() return current().muted end,
            set = function(on) sh.coop.set_voice(name, current().volume, on) end,
        }
    end
    voice_rows(rows)
    sh.menu.define{
        id = VOICES, title = "ui.options.group.voice_chat", rows = rows,
        on_open = function() define_voices() end,
        on_update = function()
            if voices_key() ~= voices_shown then define_voices() end
        end,
    }
end

define_voices()
-- Once every file ran: options.lua sorts after this one.
sh.menu.after_load(function()
    sh.menu.append_rows("options", {
        {
            kind = "submenu", id = "voice_chat", label = "ui.options.group.voice_chat",
            help = "ui.coop.pause.voices.help", submenu = VOICES,
            visible = function() return sh.coop.status().state == "playing" end,
        },
    })
    -- The same settings on the Options pages, while the title offers multiplayer (Options > Interface).
    local offered = { { key = "show_multiplayer" } }
    local audio = voice_rows({}, offered)
    audio[#audio + 1] = {
        kind = "submenu", id = "coop_voices", label = "ui.options.coop_voices", help = "ui.coop.pause.voices.help",
        submenu = VOICES, visible = function() return sh.coop.status().state == "playing" end,
    }
    sh.menu.append_rows("options.audio", audio)
    local nickname = nickname_row()
    nickname.visible_if = offered
    sh.menu.append_rows("options.interface", { nickname })
end)

-- ---- the lobby -----------------------------------------------------------------------------------------------------

local function leave_session()
    sh.coop.leave()
    message = nil
    sh.coop.browse(browse.source, browse.query)
    rebuild()
end

local function own_ready()
    for _, p in ipairs(sh.coop.status().players) do
        if p["local"] then return p.ready end
    end
    return false
end

-- A joiner whose mods differ from the host's: a table of the host's mods (and of his own that this session leaves
-- off), a short line, a bar for each mod while it downloads; the action is a button of the bar.
local MOD_WIDTHS = { 52, 56, 76 }

local function mod_status(st, m)
    if st.mods_stage == "download" and not m.have and m.received < m.bytes then
        return "@accent:" .. (m.received * 100 // math.max(1, m.bytes)) .. "%"
    end
    if m.have or (m.bytes > 0 and m.received >= m.bytes) then return "ui.coop.mods.status.have" end
    return "@accent:ui.coop.mods.status.get"
end

-- The player's own running mods that the host does not play with: off for this session.
local function own_mods_off(st)
    local hosts = {}
    for _, m in ipairs(st.mods) do
        hosts[m.id] = true
    end
    local off = {}
    for _, m in ipairs(sh.mods.list()) do
        if m.running and not hosts[m.id] then off[#off + 1] = m end
    end
    return off
end

local function mods_rows(st, rows)
    message_rows(rows, message)
    if st.mods_stage == "" then
        rows[#rows + 1] = note("ui.coop.mods.waiting")
        return
    end
    local off = own_mods_off(st)
    -- What the table cannot say: the question, the mod that is coming and how far, the restart or the join that
    -- follows. Each mod's own progress is in its row too.
    if st.mods_stage == "offer" and #st.mods > 0 and st.mods_bytes > 0 then
        local ids = {}
        for _, m in ipairs(st.mods) do
            if not m.have then ids[#ids + 1] = m.id end
        end
        rows[#rows + 1] = note("ui.coop.mods.ask", { mods = table.concat(ids, ", "), size = size_text(st.mods_bytes) },
            { id = "line" })
    elseif st.mods_stage == "download" then
        for _, m in ipairs(st.mods) do
            if not m.have and m.received < m.bytes then
                rows[#rows + 1] = note("ui.coop.mods.downloading",
                    { id = m.id, percent = tostring(m.received * 100 // math.max(1, m.bytes)) }, { id = "line" })
                break
            end
        end
    elseif st.mods_stage == "apply" then
        rows[#rows + 1] = note("ui.coop.mods.apply", nil, { id = "line" })
    elseif st.mods_stage == "restart" then
        rows[#rows + 1] = note("ui.coop.mods.restart", nil, { id = "line" })
    elseif st.mods_stage == "manual" then
        rows[#rows + 1] = note("ui.coop.mods.manual", nil, { id = "line" })
    end
    rows[#rows + 1] = {
        kind = "header", id = "columns", label = "ui.coop.mods.col.mod", cell_widths = MOD_WIDTHS,
        cells = { "ui.coop.mods.col.version", "ui.coop.mods.col.size", "ui.coop.mods.col.status" },
    }
    for i, m in ipairs(st.mods) do
        rows[#rows + 1] = {
            kind = "info", id = "mod." .. i, label = m.id, cut = "end", cell_widths = MOD_WIDTHS,
            cells = { m.version ~= "" and m.version or "-", size_text(m.bytes), mod_status(st, m) },
        }
    end
    for i, m in ipairs(off) do
        rows[#rows + 1] = {
            kind = "info", id = "own." .. i, label = m.name, cut = "end", cell_widths = MOD_WIDTHS,
            cells = { m.version ~= "" and m.version or "-", "", "@dim:ui.coop.mods.status.off" },
        }
    end
    if #st.mods == 0 and #off == 0 then
        rows[#rows + 1] = note("ui.coop.room.no_mods", nil, { id = "no_mods" })
    end
end

local function mods_buttons(st)
    local buttons = {
        {
            id = "cancel", label = st.mods_stage == "offer" and "ui.coop.mods.no" or "ui.coop.nav.cancel",
            help = "ui.coop.mods.cancel.help",
            activate = function() leave_session() end,
        },
    }
    if st.mods_stage == "offer" then
        -- Nothing to download when the host has no mods, or every one of his is here already: only the restart.
        local label, help = "ui.coop.mods.yes", "ui.coop.mods.yes.help"
        if #st.mods == 0 then
            label, help = "ui.coop.mods.restart_button", "ui.coop.mods.restart_without.help"
        elseif st.mods_bytes == 0 then
            label, help = "ui.coop.mods.restart_button", "ui.coop.mods.restart_with.help"
        end
        buttons[#buttons + 1] = {
            id = "download", label = label, help = help,
            activate = function()
                -- He comes back ready (from the join after the download, or from a restart): it was his choice to play.
                sh.coop.ready(true)
                message = answer_of(sh.coop.download_mods())
                rebuild()
            end,
        }
    end
    return buttons
end

-- The table of players: the name, then character, ready, ping and how this game reaches him, from the right.
local PLAYER_WIDTHS = { 60, 60, 44, -80 }

local function character_label(id)
    for _, c in ipairs(sh.coop.characters()) do
        if c.id == id then return c.label end
    end
    return map_text(id)
end

-- "direct", "relay 1.2.3.4:3478", "via host" -> the column's word.
local function path_text(path)
    if path == nil or path == "" then return "-" end
    if string.sub(path, 1, 5) == "relay" then return "ui.coop.path.relay" end
    if path == "via host" then return "ui.coop.path.via_host" end
    if path == "direct" then return "ui.coop.path.direct" end
    return path
end

local function player_cells(st, p)
    local ready
    if p.index == 0 then
        ready = "ui.coop.lobby.host"
    else
        ready = p.ready and "@check" or "@dim:ui.coop.lobby.not_ready"
    end
    local ping = (p.ping_ms or -1) >= 0 and (p.ping_ms .. " ms") or "-"
    local path = p["local"] and "-" or path_text(p.path)
    if not st.host and p.index == 0 then path = path_text(st.path) end
    return { character_label(p.character), ready, ping, path }
end

local define_lobby_settings

local function players_table(st, rows, for_host_actions)
    rows[#rows + 1] = {
        kind = "header", id = "players", label = "ui.coop.lobby.col.name", cell_widths = PLAYER_WIDTHS,
        cells = { "ui.coop.lobby.col.character", "ui.coop.lobby.col.ready", "ui.coop.lobby.col.ping",
                  "ui.coop.lobby.col.path" },
    }
    for _, p in ipairs(st.players) do
        local row = {
            kind = "action", id = "player." .. p.index, label = p["local"] and "ui.coop.lobby.you" or p.name,
            args = p["local"] and { name = p.name } or nil, cut = "end", help = "ui.coop.lobby.player.help",
            cell_widths = PLAYER_WIDTHS, cells = player_cells(st, p), portrait = p.character,
        }
        -- The host opens another player's row to kick or ban him; a row is a stop of the cursor either way, so
        -- the list scrolls on a phone as the keys move through it.
        if for_host_actions and st.host and not p["local"] then
            row.help = "ui.coop.lobby.player.host_help"
            row.activate = function()
                define_lobby_settings()
                sh.menu.enter(ID .. ".lobby_settings")
                sh.menu.focus(ID .. ".lobby_settings", "kick." .. p.index)
            end
        else
            row.activate = function() end
        end
        rows[#rows + 1] = row
    end
end

local function session_rows(st, rows)
    local connecting = st.state == "connecting"
    if connecting then
        rows[#rows + 1] = { kind = "info", id = "state", label = "ui.coop.state.connecting" }
    end
    if st.code ~= "" then
        rows[#rows + 1] = {
            kind = "action", id = "code", label = "ui.coop.code", help = "ui.coop.code.help", args = { code = st.code },
            activate = function() sh.coop.copy(st.code) end,
        }
    end
    -- Connect by address needs no code: the address is worth showing to whoever can reach it.
    if st.host and st.address ~= "" then
        rows[#rows + 1] = {
            kind = "action", id = "address", label = "ui.coop.address", help = "ui.coop.address.help",
            args = { address = st.address },
            activate = function() sh.coop.copy(st.address) end,
        }
    end
    if st.host and st.closed then
        rows[#rows + 1] = note("ui.coop.pause.lobby_closed", nil, { id = "closed", value_tone = "accent" })
    elseif st.host and st.public then
        rows[#rows + 1] = note(st.locked and "ui.coop.lobby.public_locked" or "ui.coop.lobby.public", nil,
                               { id = "public" })
    end
    message_rows(rows, message)
    if connecting then return end
    players_table(st, rows, true)
    rows[#rows + 1] = { kind = "header", id = "game", label = "ui.coop.game_header" }
    local characters = {}
    for _, c in ipairs(sh.coop.characters()) do
        if not c.taken then
            characters[#characters + 1] = { value = c.id, label = c.label }
        end
    end
    local own = ""
    for _, p in ipairs(st.players) do
        if p["local"] then own = p.character end
    end
    rows[#rows + 1] = {
        kind = "choice", id = "character", label = "ui.coop.character", help = "ui.coop.character.help",
        choices = characters, portrait = true,
        get = function() return own end,
        set = function(v)
            message = answer_of(sh.coop.character(v))
            rebuild()
        end,
    }
    if st.host then
        if st.save == "" then
            rows[#rows + 1] = {
                kind = "choice", id = "difficulty", label = "ui.coop.difficulty", choices = difficulty_choices(),
                get = function() return tostring(sh.coop.status().difficulty) end,
                set = function(v) message = answer_of(sh.coop.difficulty(tonumber(v))) end,
            }
        else
            rows[#rows + 1] = note("ui.coop.begin.picked", { number = st.save })
        end
        rows[#rows + 1] = {
            kind = "toggle", id = "cheats", label = "ui.coop.cheats", help = "ui.coop.cheats.help",
            get = function() return sh.coop.status().cheats end,
            set = function(on) message = answer_of(sh.coop.cheats(on)) end,
        }
        rows[#rows + 1] = {
            kind = "choice", id = "skip_mode", label = "ui.coop.skip_mode", help = "ui.coop.skip_mode.help",
            choices = {
                { value = "host", label = "ui.coop.skip_mode.host" },
                { value = "anyone", label = "ui.coop.skip_mode.anyone" },
            },
            get = function() return sh.coop.status().skip_mode end,
            set = function(v) message = answer_of(sh.coop.set_skip_mode(v)) end,
        }
        rows[#rows + 1] = {
            kind = "toggle", id = "friendly_fire", label = "ui.coop.friendly_fire",
            help = "ui.coop.friendly_fire.help",
            get = function() return sh.coop.status().friendly_fire end,
            set = function(on) message = answer_of(sh.coop.set_friendly_fire(on)) end,
        }
        -- The room's percents, among the steps of coop.json.
        local function percents(steps)
            local choices = {}
            for _, v in ipairs(steps) do
                choices[#choices + 1] = { value = tostring(v), label = v .. "%" }
            end
            return choices
        end
        rows[#rows + 1] = {
            kind = "choice", id = "friendly_fire_percent", label = "ui.coop.friendly_fire_percent",
            help = "ui.coop.friendly_fire_percent.help", choices = percents(st.friendly_fire_steps),
            args = { default = tostring(st.friendly_fire_default) },
            visible = function() return sh.coop.status().friendly_fire end,
            get = function() return tostring(sh.coop.status().friendly_fire_percent) end,
            set = function(v) message = answer_of(sh.coop.set_friendly_fire_percent(tonumber(v))) end,
        }
        rows[#rows + 1] = {
            kind = "choice", id = "monster_health", label = "ui.coop.monster_health",
            help = "ui.coop.monster_health.help", choices = percents(st.monster_health_steps),
            args = { default = tostring(st.monster_health_default) },
            get = function() return tostring(sh.coop.status().monster_health_percent) end,
            set = function(v) message = answer_of(sh.coop.set_monster_health(tonumber(v))) end,
        }
        rows[#rows + 1] = {
            kind = "choice", id = "revive_health", label = "ui.coop.revive_health",
            help = "ui.coop.revive_health.help", choices = percents(st.revive_health_steps),
            args = { default = tostring(st.revive_health_default) },
            get = function() return tostring(sh.coop.status().revive_health_percent) end,
            set = function(v) message = answer_of(sh.coop.set_revive_health(tonumber(v))) end,
        }
    else
        local level = ({ [-1] = "easy", [0] = "normal", [1] = "hard" })[st.difficulty] or "normal"
        rows[#rows + 1] = note("ui.coop.difficulty_is." .. level)
        rows[#rows + 1] = note(st.cheats and "ui.coop.cheats_on_note" or "ui.coop.cheats_off_note")
        rows[#rows + 1] = note(st.skip_mode == "anyone" and "ui.coop.skip_mode.anyone_note" or
                               "ui.coop.skip_mode.host_note")
        rows[#rows + 1] = note(st.friendly_fire and "ui.coop.friendly_fire.on_note" or
                               "ui.coop.friendly_fire.off_note")
        if st.friendly_fire then
            rows[#rows + 1] = note("ui.coop.friendly_fire_percent.note", { percent = st.friendly_fire_percent })
        end
        rows[#rows + 1] = note("ui.coop.monster_health.note", { percent = st.monster_health_percent })
        rows[#rows + 1] = note("ui.coop.revive_health.note", { percent = st.revive_health_percent })
    end
end

local SETTINGS_BUTTON = {
    id = "settings", label = "ui.coop.browser.settings", help = "ui.coop.browser.settings.help",
    activate = function()
        settings_message = nil
        define_settings()
        sh.menu.enter(ID .. ".settings")
    end,
}

local function session_buttons(st)
    local buttons = {
        {
            id = "leave", label = "ui.coop.leave", help = "ui.coop.leave.help", confirm = "ui.coop.leave.confirm",
            activate = leave_session,
        },
    }
    if st.state == "connecting" then return buttons end
    buttons[#buttons + 1] = SETTINGS_BUTTON
    -- The chat of the waiting lobby, in a window of its own (the voice chat runs here as in the game).
    buttons[#buttons + 1] = {
        id = "chat", label = "ui.coop.lobby.chat", help = "ui.coop.chat.help", blink = chat_unread,
        activate = function()
            define_chat()
            sh.menu.enter(CHAT)
        end,
    }
    if st.host then
        buttons[#buttons + 1] = {
            id = "lobby_settings", label = "ui.coop.lobby.settings", help = "ui.coop.lobby.settings.help",
            activate = function()
                define_lobby_settings()
                sh.menu.enter(ID .. ".lobby_settings")
            end,
        }
        buttons[#buttons + 1] = {
            -- The lobby stays open until the game starts (the start closes it for every player): a refused start
            -- leaves the host here, not on the title.
            id = "start", label = "ui.coop.start", help = "ui.coop.start.help",
            activate = function()
                local save = sh.coop.status().save
                if save ~= "" then
                    message = answer_of(sh.coop.start_save(save))
                else
                    message = answer_of(sh.coop.start())
                end
                local refused = message ~= nil
                -- Who is not ready is told in a toast.
                if refused and message[1] == "ui.coop.start.not_ready" then message = nil end
                if refused then rebuild() end
            end,
        }
        -- Back from a game everyone lost: the host may go on from the session's last save point instead (none: a
        -- new game).
        if st.lost then
            buttons[#buttons + 1] = {
                id = "continue", label = "ui.coop.continue", help = "ui.coop.continue.help",
                activate = function()
                    message = answer_of(sh.coop.continue_game())
                    local refused = message ~= nil
                    if refused and message[1] == "ui.coop.start.not_ready" then message = nil end
                    if refused then rebuild() end
                end,
            }
        end
    else
        local ready = own_ready()
        buttons[#buttons + 1] = {
            id = "ready", label = ready and "ui.coop.lobby.unready" or "ui.coop.ready",
            help = ready and "ui.coop.lobby.unready.help" or "ui.coop.ready.help",
            activate = function()
                message = answer_of(sh.coop.ready(not own_ready()))
                rebuild()
            end,
        }
    end
    return buttons
end

-- ---- the host's Lobby Settings (from the lobby and from the session's pause menu) ---------------------------------

local LOBBY_SETTINGS = ID .. ".lobby_settings"
local lobby_message

local function lobby_key()
    local st = sh.coop.status()
    local parts = { tostring(st.closed), st.room_name, tostring(st.host), st.state,
                    lobby_message and lobby_message[1] or "" }
    for _, p in ipairs(st.players) do
        parts[#parts + 1] = p.index .. "/" .. p.name .. "/" .. p.character
    end
    for _, b in ipairs(st.banned) do
        parts[#parts + 1] = "ban/" .. b
    end
    return table.concat(parts, "|")
end
local lobby_shown

define_lobby_settings = function()
    lobby_shown = lobby_key()
    local st = sh.coop.status()
    local rows = {}
    rows[#rows + 1] = {
        kind = "toggle", id = "open", label = "ui.coop.lobby.open", help = "ui.coop.lobby.open.help",
        get = function() return not sh.coop.lobby_closed() end,
        set = function(on)
            lobby_message = answer_of(sh.coop.set_lobby_closed(not on))
            define_lobby_settings()
        end,
    }
    -- Typed in the lobby; the session's pause menu over the game has no line to type into.
    rows[#rows + 1] = {
        kind = "text", id = "name", label = "ui.coop.lobby.name", help = "ui.coop.lobby.name.help",
        placeholder = st.room_name, max_length = MAX_NAME,
        visible = function() return sh.coop.status().state ~= "playing" end,
        get = function() return sh.coop.status().room_name end,
        set = function(v)
            lobby_message = answer_of(sh.coop.rename_room(v))
            define_lobby_settings()
        end,
    }
    message_rows(rows, lobby_message)
    rows[#rows + 1] = { kind = "header", id = "group.players", label = "ui.coop.players" }
    -- Each other player: his line, then Kick and Ban (each asked again).
    local others = 0
    for _, p in ipairs(st.players) do
        if not p["local"] then
            others = others + 1
            local index = p.index
            rows[#rows + 1] = {
                kind = "info", id = "player." .. index, label = p.name, cut = "end", cell_widths = PLAYER_WIDTHS,
                cells = player_cells(st, p),
            }
            rows[#rows + 1] = {
                kind = "action", id = "kick." .. index, label = "ui.coop.lobby.kick", args = { name = p.name },
                help = "ui.coop.lobby.kick.help", confirm = "ui.coop.lobby.kick.confirm", cut = "end",
                activate = function()
                    lobby_message = answer_of(sh.coop.kick(index, false))
                    define_lobby_settings()
                end,
            }
            rows[#rows + 1] = {
                kind = "action", id = "ban." .. index, label = "ui.coop.lobby.ban", args = { name = p.name },
                help = "ui.coop.lobby.ban.help", confirm = "ui.coop.lobby.ban.confirm", cut = "end",
                activate = function()
                    lobby_message = answer_of(sh.coop.kick(index, true))
                    define_lobby_settings()
                end,
            }
        end
    end
    if others == 0 then rows[#rows + 1] = note("ui.coop.pause.nobody", nil, { id = "nobody" }) end
    if #st.banned > 0 then
        rows[#rows + 1] = { kind = "header", id = "group.banned", label = "ui.coop.lobby.banned" }
        for i, name in ipairs(st.banned) do
            rows[#rows + 1] = {
                kind = "action", id = "unban." .. i, label = "ui.coop.lobby.unban", args = { name = name },
                help = "ui.coop.lobby.unban.help", cut = "end",
                activate = function()
                    lobby_message = answer_of(sh.coop.unban(name))
                    define_lobby_settings()
                end,
            }
        end
    end
    sh.menu.define{
        id = LOBBY_SETTINGS, title = "ui.coop.lobby.settings", buttons = { BACK },
        -- Black in the lobby like the other pages; over the game (the session's pause menu) the game stays seen.
        background = st.state ~= "playing" and SETTINGS_BACKGROUND or nil,
        rows = rows,
        on_open = function()
            lobby_message = nil
            define_lobby_settings()
        end,
        on_update = function()
            if lobby_key() ~= lobby_shown then define_lobby_settings() end
        end,
    }
end

-- ---- the Give window over the inventory (src/features/coop/coop_give.cpp hosts it) ------------------------------

local GIVE = ID .. ".give"
-- The count's row: its cells (the arrows and the number) and what a click on each column does.
local GIVE_COUNT_WIDTHS = { 26, 14, 30, 14, 26 }
local GIVE_COUNT_STEPS = { [1] = -10, [2] = -1, [4] = 1, [5] = 10 }
local give = { player = -1, count = 1, message = nil }

local function give_key(o)
    local parts = { o.item, tostring(o.max), give.message and give.message[1] or "" }
    for _, p in ipairs(o.players) do
        parts[#parts + 1] = p.index .. "/" .. p.name
    end
    return table.concat(parts, "|")
end
local give_shown

local define_give
define_give = function()
    local o = sh.coop.give_offer()
    give_shown = give_key(o)
    local rows = {}
    local present = false
    local choices = {}
    for _, p in ipairs(o.players) do
        choices[#choices + 1] = { value = tostring(p.index), label = p.name }
        if p.index == give.player then present = true end
    end
    if not present then give.player = #o.players > 0 and o.players[1].index or -1 end
    give.count = math.max(1, math.min(give.count, math.max(1, o.max)))
    if #o.players == 0 then
        rows[#rows + 1] = note("ui.coop.give.nobody", nil, { id = "nobody", value_tone = "warning" })
    else
        rows[#rows + 1] = {
            kind = "choice", id = "player", label = "ui.coop.give.player", help = "ui.coop.give.player.help",
            choices = choices,
            get = function() return tostring(give.player) end,
            set = function(v) give.player = tonumber(v) end,
        }
    end
    if o.max > 1 then
        -- The count between its arrows, each a button for a click or a tap: one less, one more, and ten at the
        -- ends. Left and Right step it too (held: faster and faster), Q and E or the shoulder buttons by ten.
        local function by(n)
            local count = math.max(1, math.min(o.max, give.count + n))
            if count == give.count then return false end
            give.count = count
            define_give()
            return true
        end
        local function arrow(text, n)
            local stuck = (n < 0 and give.count <= 1) or (n > 0 and give.count >= o.max)
            return stuck and "@dim:" .. text or text
        end
        rows[#rows + 1] = {
            kind = "setting", id = "count", label = "ui.coop.give.count", help = "ui.coop.give.count.help",
            cells = { arrow("◀◀", -10), arrow("◀", -1), tostring(give.count), arrow("▶", 1), arrow("▶▶", 10) },
            cell_widths = GIVE_COUNT_WIDTHS,
            step = function(dir) by(dir) end,
            on_cell = function(column)
                local n = GIVE_COUNT_STEPS[column]
                if n then by(n) end
                return n ~= nil
            end,
        }
    end
    message_rows(rows, give.message)
    sh.menu.define{
        id = GIVE, title = o.label ~= "" and o.label or "ui.coop.give", dialog = true, rows = rows,
        buttons = {
            CANCEL,
            {
                id = "give", label = "ui.coop.give", help = "ui.coop.give.help",
                enabled = function() return give.player >= 0 end,
                activate = function()
                    local ok, err = sh.coop.give_to(give.player, give.count)
                    if ok then
                        sh.coop.close_give()
                    else
                        give.message = answer_of(ok, err)
                        define_give()
                    end
                end,
            },
        },
        on_open = function()
            give.message = nil
            give.count = 1
            define_give()
            sh.menu.focus(GIVE, #sh.coop.give_offer().players > 0 and "player" or "nobody")
        end,
        on_update = function()
            if give_key(sh.coop.give_offer()) ~= give_shown then define_give() end
        end,
    }
end

-- ---- the root pages ------------------------------------------------------------------------------------------------

-- What the pages show: a new value redefines them.
local function key_of(st)
    local parts = { st.state, st.code, st.path, st.error, tostring(st.cheats), tostring(st.difficulty), st.story,
                    message and message[1] or "", st.mods_stage, tostring(#st.mods), tostring(percent(st)),
                    tostring(st.session_mods), st.save, sort.column, tostring(sort.down), st.room_name,
                    tostring(st.closed), tostring(#st.banned), st.skip_mode, tostring(st.friendly_fire),
                    tostring(st.friendly_fire_percent), tostring(st.monster_health_percent),
                    tostring(st.revive_health_percent) }
    for _, p in ipairs(st.players) do
        parts[#parts + 1] = p.name .. "/" .. p.character .. "/" .. tostring(p.ready) .. "/" .. (p.ping_ms // 50) ..
            "/" .. p.path
    end
    local lines = sh.coop.chat()
    parts[#parts + 1] = #lines .. "/" .. (lines[#lines] and lines[#lines].text or "")
    if st.state ~= "off" and st.state ~= "failed" then
        parts[#parts + 1] = tostring(st.ping_ms // 50)
    else
        local b = sh.coop.browser()
        parts[#parts + 1] = b.source .. "/" .. b.state .. "/" .. b.error .. "/" .. browse.query .. "/" ..
            tostring(b.lan_ok)
        for _, g in ipairs(sh.coop.games()) do
            parts[#parts + 1] = g.target .. "/" .. g.name .. "/" .. g.players .. "/" .. g.max_players .. "/" ..
                tostring(g.started) .. "/" .. g.map .. "/" .. tostring(g.locked) .. "/" .. ((g.ping_ms or -1) // 10) ..
                "/" .. #(g.mods or {})
        end
    end
    return table.concat(parts, "|")
end

-- Whether the browser's focus went to its first room since the page was last entered, by page id.
local room_focused = {}

local function rows_have(rows, id)
    for _, r in ipairs(rows) do
        if r.id == id then return true end
    end
    return false
end

local TABS = {
    { id = "internet", label = "ui.coop.browser.tab.internet", menu = ID },
    { id = "lan", label = "ui.coop.browser.tab.lan", menu = LAN },
}

local function define_page(id, source, stage, st)
    local rows = {}
    local buttons
    if stage == "browser" then
        browser_rows(st, rows, source)
        buttons = browser_buttons(source)
    else
        if stage == "mods" then
            mods_rows(st, rows)
        else
            session_rows(st, rows)
        end
        buttons = stage == "mods" and mods_buttons(st) or session_buttons(st)
    end
    local function check()
        if key_of(sh.coop.status()) ~= shown_key then
            rebuild()
            -- A join that failed (or a session that ended) lands back on the browser: its list runs again.
            local now = sh.coop.status()
            if (now.state == "off" or now.state == "failed") and sh.coop.browser().state == "off" then
                sh.coop.browse(browse.source, browse.query)
            end
        end
    end
    sh.menu.define{
        id = id,
        title = stage == "session" and st.room_name ~= "" and st.room_name or "ui.coop.title",
        background = stage == "browser" and BACKGROUND or LOBBY_BACKGROUND,
        -- The browser's two tabs; the lobby has none.
        tabs = (stage == "browser" and id == ID) and TABS or nil,
        -- The browser's and the lobby's tables fit one screen at an even, smaller size (a phone's too).
        dense = true,
        buttons = buttons,
        rows = rows,
        -- Back in a room leaves it as the Leave button does, after the same question, and the page shows the
        -- rooms again: the room never outlives its page (the title's Continue would start a game alone).
        leave_confirm = stage ~= "browser" and function() return "ui.coop.leave.confirm" end or nil,
        on_leave = stage ~= "browser" and function(yes)
            if yes then leave_session() end
            return false
        end or nil,
        on_open = function()
            room_focused[id] = false
            if stage == "browser" then
                room_focused[id] = rows_have(rows, "room.1")
                sh.menu.focus(id, room_focused[id] and "room.1" or "columns")
            end
            local now = sh.coop.status()
            if stage == "browser" and (now.state == "off" or now.state == "failed") then
                -- A browser opened anew shows no error of a session before it: only an action of this visit
                -- (a join that failed) puts one there.
                sh.coop.clear_error()
                message = nil
            end
            if now.state == "off" or now.state == "failed" then
                -- The tab shown is the list asked for.
                if browse.source ~= source or sh.coop.browser().source ~= source then
                    browse.source = source
                    sh.coop.browse(source, browse.query)
                    sh.coop.measure_relays()
                elseif sh.coop.browser().state == "off" then
                    sh.coop.browse(source, browse.query)
                end
            end
            check()
        end,
        on_update = check,
    }
    -- Another page starts at its top: the row selected on the last one may be a note here, or out of the window.
    -- The browser starts on its first room (on its table while there is none), never on the filter: a phone would
    -- open its keyboard the moment the filter is tapped by mistake, and the rooms are what the player came for.
    if stage == "browser" then
        local first_room = rows_have(rows, "room.1")
        if stage ~= shown_stage or (first_room and not room_focused[id]) then
            sh.menu.focus(id, first_room and "room.1" or "columns")
            room_focused[id] = first_room
        end
    elseif stage ~= shown_stage then
        for _, r in ipairs(rows) do
            if r.id and r.kind ~= "info" then
                sh.menu.focus(id, r.id)
                break
            end
        end
    end
end

rebuild = function()
    local st = sh.coop.status()
    shown_key = key_of(st)
    -- A join by address that the host answered with "needs a password" (or a wrong one): the Connect dialog comes
    -- back with the password asked.
    if connect.pending and st.state ~= "connecting" then
        connect.pending = false
        local key = split_error(st.error)
        if st.state == "failed" and (key == "ui.coop.error.password_required" or key == "ui.coop.error.wrong_password") then
            connect.asks_password = true
            connect_message = { key, "" }
            define_connect()
            sh.menu.enter(ID .. ".connect")
        end
    end
    local stage
    if st.state == "off" or st.state == "failed" then
        stage = "browser"
    elseif st.state == "mods" then
        stage = "mods"
    else
        stage = "session"
    end
    define_page(ID, "internet", stage, st)
    define_page(LAN, "lan", stage, st)
    shown_stage = stage
end

rebuild()
define_lobby_settings()
define_give()
define_room()
define_create()
define_connect()
define_settings()
define_pause()
