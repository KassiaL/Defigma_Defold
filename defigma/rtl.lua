---Mirrors nodes marked with `{"custom_parameters":"rtl"}` in Figma for right-to-left locales by
---negating their own `scale.x`. The authored scale and pivot are captured whenever the node holds
---its editor state, so switching back to a left-to-right locale restores them exactly.

local events = require("event.events")
local screen = require("defigma.screen")

---@class defigma_rtl_entry
---@field scale vector3 authored scale
---@field pivot constant? authored pivot of a text node
---@field content node? node between a container and its children that carries the mirroring

local PARAM = "rtl"
local RTL_LANGUAGES = { ar = true }

local MIRRORED_PIVOT = {
	[gui.PIVOT_W] = gui.PIVOT_E,
	[gui.PIVOT_E] = gui.PIVOT_W,
	[gui.PIVOT_NW] = gui.PIVOT_NE,
	[gui.PIVOT_NE] = gui.PIVOT_NW,
	[gui.PIVOT_SW] = gui.PIVOT_SE,
	[gui.PIVOT_SE] = gui.PIVOT_SW
}

local language = nil
local next_content_index = 0
---The world direction each content node keeps in a right-to-left locale, by its id: clones copy the
---id, so a clone moved anywhere keeps the look of the node it was cloned from. Every tag of the
---authored tree flips once more: the screen wrapper mirrors, a tag inside it restores, a tag inside
---that one mirrors again.
---@type table<hash, number>
local content_world_signs = {}

local M = {}

---@param code string?
---@return boolean
function M.is_rtl_language(code)
	return RTL_LANGUAGES[code] == true
end

---@return boolean
local function is_rtl_language()
	return M.is_rtl_language(language)
end

---Text keeps its own orientation, so its horizontal pivot has to be swapped for the node to stay
---inside the reflected box.
---@param node node
---@param entry defigma_rtl_entry
---@param is_rtl boolean
local function apply_pivot(node, entry, is_rtl)
	local pivot = entry.pivot
	if not pivot then return end
	local mirrored = MIRRORED_PIVOT[pivot]
	if not mirrored then return end
	gui.set_pivot(node, is_rtl and mirrored or pivot)
end

---Only the sign of x comes from the authored scale: the magnitude a text component fitted the text
---to stays as it is.
---@param node node
---@param entry defigma_rtl_entry
---@param is_rtl boolean
local function apply_scale(node, entry, is_rtl)
	local authored_sign = entry.scale.x < 0 and -1 or 1
	local scale = gui.get_scale(node)
	scale.x = (is_rtl and -authored_sign or authored_sign) * math.abs(scale.x)
	gui.set_scale(node, scale)
end

---@param node node
---@return node[]
local function children_in_order(node)
	local children = {}
	for _, descendant in pairs(gui.get_tree(node)) do
		if descendant ~= node and gui.get_parent(descendant) == node then
			children[#children + 1] = descendant
		end
	end
	table.sort(children, function(a, b) return gui.get_index(a) < gui.get_index(b) end)
	return children
end

---Code scales, animates and clones containers (template roots, popup panels), which would wipe a
---mirroring kept in their own scale. Their children are moved under an empty node of their own that
---carries it instead; a node without children keeps the mirroring in its own scale.
---@param root node
---@param world_sign number
---@return node?
local function create_content(root, world_sign)
	local children = children_in_order(root)
	if #children == 0 or gui.get_type(root) == gui.TYPE_TEXT then
		return nil
	end
	local content = gui.new_box_node(vmath.vector3(), vmath.vector3())
	next_content_index = next_content_index + 1
	local id = hash("defigma_rtl_content_" .. next_content_index)
	gui.set_id(content, id)
	content_world_signs[id] = world_sign
	gui.set_adjust_mode(content, gui.get_adjust_mode(root))
	gui.set_inherit_alpha(content, true)
	gui.set_parent(content, root, false)
	for _, child in ipairs(children) do
		gui.set_parent(child, content, false)
	end
	return content
end

---@param self table
---@return table<hash, boolean>
local function tagged_ids(self)
	local result = {}
	for node_id, value in pairs(self.defigma.data.params) do
		if value == PARAM then
			result[hash(node_id)] = true
		end
	end
	for node_id, value in pairs(self.defigma.runtime_params) do
		if value == PARAM then
			result[node_id] = true
		end
	end
	return result
end

---@param self table
---@param node node
---@return number
local function authored_world_sign(self, node)
	local tagged = tagged_ids(self)
	local sign = -1
	local parent = gui.get_parent(node)
	while parent do
		if tagged[gui.get_id(parent)] then
			sign = -sign
		end
		parent = gui.get_parent(parent)
	end
	return sign
end

---@param node node?
---@return number
local function scene_sign(node)
	local sign = 1
	while node do
		if gui.get_scale(node).x < 0 then
			sign = -sign
		end
		node = gui.get_parent(node)
	end
	return sign
end

---@param content node
---@param world_sign number
local function apply_content(content, world_sign)
	local sign = is_rtl_language() and world_sign * scene_sign(gui.get_parent(content)) or 1
	gui.set_scale(content, vmath.vector3(sign, 1, 1))
end

---@param node node
---@return integer
local function depth(node)
	local result = 0
	local parent = gui.get_parent(node)
	while parent do
		result = result + 1
		parent = gui.get_parent(parent)
	end
	return result
end

---Outer contents first: an inner one reads the direction the outer ones already gave its parents.
---@param node node
local function apply_contents_under(node)
	local contents = {}
	for _, descendant in pairs(gui.get_tree(node)) do
		if content_world_signs[gui.get_id(descendant)] then
			contents[#contents + 1] = { node = descendant, depth = depth(descendant) }
		end
	end
	table.sort(contents, function(a, b) return a.depth < b.depth end)
	for _, content in ipairs(contents) do
		apply_content(content.node, content_world_signs[gui.get_id(content.node)])
	end
end

local set_parent = gui.set_parent
---@diagnostic disable-next-line: duplicate-set-field
gui.set_parent = function(node, parent, keep_scene_transform)
	set_parent(node, parent, keep_scene_transform)
	if is_rtl_language() then
		apply_contents_under(node)
	end
end

---@param self table
---@param node_id string|hash
---@param value any
---@param state table<string|hash, defigma_rtl_entry>
---@param capture boolean the node holds its authored state again and has to be re-read
local function apply(self, node_id, value, state, capture)
	if value ~= PARAM then return end
	local node = gui.get_node(node_id)
	local entry = state[node_id]
	if not entry or capture then
		entry = {
			scale = gui.get_scale(node),
			pivot = gui.get_type(node) == gui.TYPE_TEXT and gui.get_pivot(node) or nil,
			content = entry and entry.content or create_content(node, authored_world_sign(self, node))
		}
		state[node_id] = entry
	end
	local is_rtl = is_rtl_language()
	if entry.content then
		apply_contents_under(node)
		return
	end
	apply_scale(node, entry, is_rtl)
	apply_pivot(node, entry, is_rtl)
end

---@type defigma_feature
local feature = {
	init = function(self, node_id, value, state)
		apply(self, node_id, value, state, true)
	end,
	layout_changed = function(self, node_id, value, state)
		apply(self, node_id, value, state, not screen.is_runtime_param(self, node_id))
	end,
	language_changed = function(self, node_id, value, state)
		apply(self, node_id, value, state, false)
	end,
	final = function(_, node_id, value, state)
		if value == PARAM then
			state[node_id] = nil
		end
	end
}

screen.register(feature)

---@param node node
---@param root node
---@return boolean
local function is_under(node, root)
	local parent = gui.get_parent(node)
	while parent do
		if parent == root then
			return true
		end
		parent = gui.get_parent(parent)
	end
	return false
end

---A tracked node tags a subtree that was authored somewhere else, so the direction its tags keep is
---counted again along the chain they have now: tags the subtree left behind no longer flip it.
---@param self table
---@param root node
local function recount_contents_under(self, root)
	for node_id, entry in pairs(self.defigma.state[feature]) do
		if entry.content then
			local node = gui.get_node(node_id)
			if is_under(node, root) then
				content_world_signs[gui.get_id(entry.content)] = authored_world_sign(self, node)
			end
		end
	end
	if is_rtl_language() then
		apply_contents_under(root)
	end
end

---Mirrors a node that is not tagged in Figma, and keeps mirroring it on every later hook. Needed for
---nodes that stop inheriting the flip at runtime — a node detached from the mirrored root no longer
---sits under it, so the flip has to be written onto the node itself.
---@param self table
---@param node_id string|hash
function M.track(self, node_id)
	screen.register_runtime_param(self, node_id, PARAM)
	recount_contents_under(self, gui.get_node(node_id))
end

---@param self table
---@param node_id hash
function M.untrack(self, node_id)
	screen.unregister_runtime_param(self, node_id)
end

---The node that holds the children of a tagged container: code that adds nodes to the container at
---runtime parents them here, so they sit under the mirroring like the nodes the screen was exported with.
---@param node node
---@return node
function M.content_of(node)
	for _, child in ipairs(children_in_order(node)) do
		if content_world_signs[gui.get_id(child)] then
			return child
		end
	end
	return node
end

---@return boolean
function M.is_rtl()
	return is_rtl_language()
end

---@param new_language string
local function language_changed(new_language)
	language = new_language
end

---Starts tracking the current language. Call once at startup, before the first `set_language`.
---@param language_changed_event string
function M.init(language_changed_event)
	events.subscribe(language_changed_event, language_changed)
end

return M
