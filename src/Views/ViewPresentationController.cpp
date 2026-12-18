#include "Views/ViewPresentationController.h"

#include <algorithm>
#include <utility>

namespace OSFUI
{
	void ViewPresentationController::AddInstantiated(const InstantiatedView& a_view)
	{
		m_instantiated[a_view.id] = a_view;
		m_changed = true;
	}

	bool ViewPresentationController::RemoveInstantiated(std::string_view a_id)
	{
		const bool changed = Close(a_id);
		if (m_instantiated.erase(std::string(a_id))) m_changed = true;
		return changed;
	}

	bool ViewPresentationController::TakeChanged()
	{
		return std::exchange(m_changed, false);
	}

	const ViewPresentationController::InstantiatedView* ViewPresentationController::FindInstantiated(std::string_view a_id) const
	{
		const auto it = m_instantiated.find(a_id);
		return it == m_instantiated.end() ? nullptr : &it->second;
	}

	bool ViewPresentationController::IsOpen(std::string_view a_id) const
	{
		const std::string id(a_id);
		return m_hudShown.contains(id) || (m_activeMenu && *m_activeMenu == id);
	}

	bool ViewPresentationController::IsInstantiated(std::string_view a_id) const
	{
		return FindInstantiated(a_id) != nullptr;
	}

	bool ViewPresentationController::Open(std::string_view a_id)
	{
		const auto* view = FindInstantiated(a_id);
		if (!view) {
			return false;  // not instantiated
		}
		const std::string id(a_id);

		if (view->kind == ViewKind::Hud) {
			const bool added = m_hudShown.insert(id).second;
			m_changed = m_changed || added;
			return added;
		}

		if (m_suspended || (m_activeMenu && *m_activeMenu == id)) {
			return false;
		}
		m_activeMenu = id;
		m_changed = true;
		return true;
	}

	bool ViewPresentationController::Close(std::string_view a_id)
	{
		const std::string id(a_id);
		bool changed = false;
		if (m_hudShown.erase(id) > 0) {
			changed = true;
		}
		if (m_activeMenu && *m_activeMenu == id) {
			if (const auto it = m_instantiated.find(id); it != m_instantiated.end() && it->second.prisma) {
				it->second.capturesInput = false;
				it->second.pausesGame = false;
				it->second.useFocusMenu = true;
			}
			m_activeMenu.reset();
			changed = true;
		}
		if (changed) m_changed = true;
		return changed;
	}

	bool ViewPresentationController::CloseActiveMenu()
	{
		if (!m_activeMenu) {
			return false;
		}
		if (const auto it = m_instantiated.find(*m_activeMenu); it != m_instantiated.end() && it->second.prisma) {
			it->second.capturesInput = false;
			it->second.pausesGame = false;
			it->second.useFocusMenu = true;
		}
		m_activeMenu.reset();
		m_changed = true;
		return true;
	}

	bool ViewPresentationController::SetOrder(std::string_view a_id, int a_order)
	{
		const auto it = m_instantiated.find(a_id);
		if (it == m_instantiated.end() || it->second.order == a_order) {
			return false;
		}
		it->second.order = a_order;
		m_changed = true;
		return true;
	}

	bool ViewPresentationController::FocusPrismaView(std::string_view a_id, bool a_pauseGame, bool a_disableFocusMenu)
	{
		const auto it = m_instantiated.find(a_id);
		if (it == m_instantiated.end() || !it->second.prisma || m_suspended) {
			return false;
		}
		const std::string id(a_id);
		if (!m_hudShown.contains(id)) {
			return false;
		}
		if (m_activeMenu && *m_activeMenu == id) {
			return false;
		}
		if (m_activeMenu) {
			if (const auto prev = m_instantiated.find(*m_activeMenu); prev != m_instantiated.end() && prev->second.prisma) {
				prev->second.capturesInput = false;
				prev->second.pausesGame = false;
				prev->second.useFocusMenu = true;
			}
		}
		it->second.capturesInput = true;
		it->second.pausesGame = a_pauseGame;
		it->second.useFocusMenu = !a_disableFocusMenu;
		m_activeMenu = id;
		m_changed = true;
		return true;
	}

	bool ViewPresentationController::UnfocusPrismaView(std::string_view a_id)
	{
		if (!m_activeMenu || *m_activeMenu != a_id) {
			return false;
		}
		if (const auto it = m_instantiated.find(*m_activeMenu); it != m_instantiated.end() && it->second.prisma) {
			it->second.capturesInput = false;
			it->second.pausesGame = false;
			it->second.useFocusMenu = true;
		}
		m_activeMenu.reset();
		m_changed = true;
		return true;
	}

	bool ViewPresentationController::SetSuspended(bool a_suspended)
	{
		if (m_suspended == a_suspended) return false;
		m_suspended = a_suspended;
		m_changed = true;
		if (m_suspended && m_activeMenu) {
			if (const auto it = m_instantiated.find(*m_activeMenu); it != m_instantiated.end() && it->second.prisma) {
				it->second.capturesInput = false;
				it->second.pausesGame = false;
				it->second.useFocusMenu = true;
			}
			m_activeMenu.reset();
		}
		return true;
	}

	bool ViewPresentationController::DesiredVisible() const
	{
		return !m_suspended && (!m_hudShown.empty() || m_activeMenu.has_value());
	}

	const ViewPresentationController::InstantiatedView* ViewPresentationController::ActiveView() const
	{
		return m_activeMenu ? FindInstantiated(*m_activeMenu) : nullptr;
	}

	bool ViewPresentationController::DesiredCapture() const
	{
		const auto* view = ActiveView();
		return view && view->capturesInput;
	}

	bool ViewPresentationController::DesiredPause() const
	{
		const auto* view = ActiveView();
		return view && view->pausesGame;
	}

	std::vector<ViewPresentationController::Layer> ViewPresentationController::DesiredLayers() const
	{
		std::vector<Layer> layers;
		layers.reserve(m_instantiated.size());
		for (const auto& [id, view] : m_instantiated) {
			Layer layer;
			layer.id = id;
			if (view.prisma) {
				layer.hidden = !m_hudShown.contains(id);
				layer.z = std::clamp(view.order, -10000, 10000);
			} else if (view.kind == ViewKind::Hud) {
				layer.hidden = !m_hudShown.contains(id);
				layer.z = std::clamp(view.order, 0, 999);
			} else if (m_activeMenu && *m_activeMenu == id) {
				layer.hidden = false;
				layer.z = 1000;
			} else {
				layer.hidden = true;
				layer.z = 1000;  // hidden; value immaterial
			}
			layer.hidden = layer.hidden || m_suspended;
			layers.push_back(std::move(layer));
		}
		return layers;
	}
}
