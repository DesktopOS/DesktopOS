#include <algorithm>
#include <cmath>
#include <ui/control.h>

// The containers: rows, columns, scroll regions and menus, which place their children by the
// lengths they declare. See library/ui/README.md#layout.
namespace desktop::ui {
namespace {
// Between scroll content and its bar.
constexpr float kBarGap = 4;

// What rows and columns share: they hold children, take no focus, and paint their children.
class BoxControl : public Control {
public:
  bool enabled(const Element &) const override { return false; }
  bool contains() const override { return true; }
  void paint(Painter &p, const Tree &tree, const Node &node, const Shown &) const override {
    for (const auto &child : node.children) {
      p.node(tree, child);
    }
  }
};

// The width a row gives each of its children from `first` on, in `width`: a definite one, kept to
// the row when they overflow it, or a share of what is left, by weight, for the children with none.
std::vector<float> widths(const Tree &tree, const Node &row, float width, size_t first = 0) {
  auto gap = row.element.gap;
  auto count = row.children.size() - std::min(first, row.children.size());
  float available = std::max(0.0f, width - gap * static_cast<float>(count ? count - 1 : 0));
  std::vector<float> definite(count), weight(count);
  float fixed = 0, weights = 0;
  for (size_t i = 0; i < count; ++i) {
    const auto &child = row.children[first + i];
    definite[i] = tree.preferred(child, available).width;
    if (definite[i] == 0) {
      weight[i] = child.element.width.kind == Length::Kind::Fill
                      ? std::max(0.0f, child.element.width.value)
                      : 1;
      weights += weight[i];
    }
    fixed += definite[i];
  }
  float share = weights > 0 ? std::max(0.0f, available - fixed) / weights : 0;
  float squeeze = fixed > available && fixed > 0 ? available / fixed : 1;
  std::vector<float> result(count);
  for (size_t i = 0; i < count; ++i) {
    result[i] = definite[i] ? definite[i] * squeeze
                            : row.children[first + i].element.width.clamp(share * weight[i]);
  }
  return result;
}

class RowControl : public BoxControl {
public:
  Role role() const override { return Role::Row; }

  // No natural width, so a row takes the width it is offered; as tall as its tallest child at the
  // width the row would give it.
  Size measure(const Tree &tree, const Node &node, Constraints constraints) const override {
    float width = std::isfinite(constraints.maxWidth) ? constraints.maxWidth : 0;
    auto given = widths(tree, node, width);
    float height = 0;
    for (size_t i = 0; i < node.children.size(); ++i) {
      height = std::max(height, tree.preferred(node.children[i], given[i]).height);
    }
    return {0, height};
  }

  // Each child is as tall as the row, or its own height at the top with alignTop.
  void arrange(Tree &tree, Node &node) const override {
    const auto bounds = node.bounds;
    auto given = widths(tree, node, bounds.width);
    float x = bounds.x;
    for (size_t i = 0; i < node.children.size(); ++i) {
      auto &child = node.children[i];
      float height = node.element.alignTop
                         ? std::min(tree.preferred(child, given[i]).height, bounds.height)
                         : bounds.height;
      tree.place(child, {x, bounds.y, given[i], height}, node.clip);
      x += given[i] + node.element.gap;
    }
    node.offset = 0;
    node.contentHeight = 0;
  }
};

// A child's width in a column: its own, up to the column's, or the column's when it fills or has
// none.
float childWidth(const Tree &tree, const Node &child, float width) {
  auto own = tree.preferred(child, width).width;
  return own ? std::min(own, width) : child.element.width.clamp(width);
}

// A column, a scroll region or a menu: children stacked downward. A column shares its height among
// the children whose height fills; a scroll region and a menu keep every child's preferred height
// and scroll what does not fit, with a bar at their right edge: always reserved in a region, and
// only while needed in a menu.
class ColumnControl : public BoxControl {
public:
  explicit ColumnControl(Role kind) : kind_(kind) {}
  Role role() const override { return kind_; }

  // No natural width; as tall as its children and the gaps between them.
  Size measure(const Tree &tree, const Node &node, Constraints constraints) const override {
    float width = std::isfinite(constraints.maxWidth) ? constraints.maxWidth : 0;
    if (kind_ == Role::Scroll) {
      width = std::max(0.0f, width - ScrollBar::kWidth - kBarGap);
    }
    float height = 0;
    for (const auto &child : node.children) {
      height += tree.preferred(child, childWidth(tree, child, width)).height + node.element.gap;
    }
    return {0, std::max(0.0f, height - node.element.gap)};
  }

  void arrange(Tree &tree, Node &node) const override {
    const auto bounds = node.bounds;
    const auto gap = node.element.gap;
    const bool menu = kind_ == Role::Menu;
    const bool scrolls = kind_ != Role::Column;

    // The bar is reserved before the children are measured, since their heights may depend on
    // their width. A menu's comes and goes with its overflow, so it is measured both ways.
    auto inner = [&](bool bar) {
      return std::max(0.0f, bounds.width - (bar ? ScrollBar::kWidth + (menu ? 0 : kBarGap) : 0));
    };
    bool bar = scrolls && !menu;
    float width = inner(bar);
    std::vector<float> heights;
    float fixed = 0, weights = 0;
    auto measureChildren = [&] {
      heights.assign(node.children.size(), 0);
      fixed = gap * static_cast<float>(node.children.empty() ? 0 : node.children.size() - 1);
      weights = 0;
      for (size_t i = 0; i < node.children.size(); ++i) {
        const auto &child = node.children[i];
        const auto &height = child.element.height;
        if (!scrolls && height.kind == Length::Kind::Fill) {
          weights += std::max(0.0f, height.value);
        } else {
          heights[i] = tree.preferred(child, childWidth(tree, child, width)).height;
          fixed += heights[i];
        }
      }
    };
    measureChildren();
    if (menu && fixed > bounds.height) {
      bar = true;
      width = inner(true);
      measureChildren();
    }
    float share = weights > 0 ? std::max(0.0f, bounds.height - fixed) / weights : 0;
    for (size_t i = 0; i < node.children.size(); ++i) {
      const auto &height = node.children[i].element.height;
      if (!scrolls && height.kind == Length::Kind::Fill) {
        heights[i] = height.clamp(share * std::max(0.0f, height.value));
      }
    }
    node.contentHeight = fixed + share * weights;
    node.offset =
        scrolls ? std::clamp(node.offset, 0.0f, std::max(0.0f, node.contentHeight - bounds.height))
                : 0;

    float y = bounds.y - node.offset;
    for (size_t i = 0; i < node.children.size(); ++i) {
      auto &child = node.children[i];
      tree.place(child, {bounds.x, y, childWidth(tree, child, width), heights[i]}, node.clip);
      y += heights[i] + gap;
    }
  }

  // A region's and a menu's bar, over its children.
  void paint(Painter &p, const Tree &tree, const Node &node, const Shown &shown) const override {
    BoxControl::paint(p, tree, node, shown);
    if (kind_ != Role::Column) {
      const auto &id = node.element.id;
      p.scrollBar(ScrollBar::of(node), tree.scrollPointed() == id,
                  tree.scrollHeld() == id ? tree.scrollPart() : ScrollPart::None, tree.arrowSunk());
    }
  }

private:
  Role kind_;
};

// A grid: rows whose first children line up in one column, as wide as the widest of them plus 4,
// with the rest of each row after it; anything else spans the grid, as a heading does. With no text
// measure to find their widths, the first column is two fifths of the grid. It stacks as a column
// does, at preferred heights.
class GridControl : public BoxControl {
public:
  Role role() const override { return Role::Grid; }

  Size measure(const Tree &tree, const Node &node, Constraints constraints) const override {
    float width = std::isfinite(constraints.maxWidth) ? constraints.maxWidth : 0;
    float column = first(tree, node, width);
    float height = 0;
    for (const auto &child : node.children) {
      height += this->height(tree, child, width, column) + node.element.gap;
    }
    return {0, std::max(0.0f, height - node.element.gap)};
  }

  void arrange(Tree &tree, Node &node) const override {
    const auto bounds = node.bounds;
    float column = first(tree, node, bounds.width);
    float y = bounds.y;
    for (auto &child : node.children) {
      float height = this->height(tree, child, bounds.width, column);
      Rect area{bounds.x, y, bounds.width, height};
      if (!lined(child)) {
        area.width = childWidth(tree, child, bounds.width);
        tree.place(child, area, node.clip);
      } else {
        // The row's own bounds span the grid; the grid places its cells.
        tree.bound(child, area, node.clip);
        auto cells = this->cells(tree, child, bounds.width, column);
        float x = bounds.x;
        for (size_t i = 0; i < child.children.size(); ++i) {
          auto &cell = child.children[i];
          float tall = child.element.alignTop
                           ? std::min(tree.preferred(cell, cells[i]).height, height)
                           : height;
          tree.place(cell, {x, y, cells[i], tall}, child.clip);
          x += cells[i] + child.element.gap;
        }
      }
      y += height + node.element.gap;
    }
    node.offset = 0;
    node.contentHeight = 0;
  }

private:
  // A row lines up in the grid; anything else spans it.
  static bool lined(const Node &child) {
    return child.element.role == Role::Row && !child.children.empty();
  }
  // The first column: the widest first child's content, plus 4.
  static float first(const Tree &tree, const Node &grid, float width) {
    float widest = 0;
    for (const auto &child : grid.children) {
      if (lined(child)) {
        const auto &cell = child.children.front();
        if (cell.element.control) {
          widest = std::max(
              widest, cell.element.control->measure(tree, cell, {0, width, 0, kUnbounded}).width);
        }
      }
    }
    return widest > 0 ? std::min(width, std::ceil(widest) + 4) : width * 2 / 5;
  }
  // A lined row's cells: the first column, then the rest of the row as a row lays it out.
  static std::vector<float> cells(const Tree &tree, const Node &row, float width, float column) {
    auto rest = widths(tree, row, std::max(0.0f, width - column - row.element.gap), 1);
    rest.insert(rest.begin(), column);
    return rest;
  }
  float height(const Tree &tree, const Node &child, float width, float column) const {
    if (!lined(child)) {
      return tree.preferred(child, childWidth(tree, child, width)).height;
    }
    auto given = cells(tree, child, width, column);
    float tallest = 0;
    for (size_t i = 0; i < child.children.size(); ++i) {
      tallest = std::max(tallest, tree.preferred(child.children[i], given[i]).height);
    }
    return tallest;
  }
};

template <Role kind> const std::shared_ptr<const Control> &stack() {
  static const std::shared_ptr<const Control> made = std::make_shared<const ColumnControl>(kind);
  return made;
}
const std::shared_ptr<const Control> &rowControl() {
  static const std::shared_ptr<const Control> made = std::make_shared<const RowControl>();
  return made;
}
} // namespace

Element column(Id id, std::vector<Element> children) {
  Element result;
  result.id = std::move(id);
  result.role = Role::Column;
  result.control = stack<Role::Column>();
  result.children = std::move(children);
  return result;
}
Element row(Id id, std::vector<Element> children) {
  auto result = column(std::move(id), std::move(children));
  result.role = Role::Row;
  result.control = rowControl();
  return result;
}
Element scroll(Id id, std::vector<Element> children, float height) {
  auto result = column(std::move(id), std::move(children));
  result.role = Role::Scroll;
  result.control = stack<Role::Scroll>();
  result.height = height > 0 ? height : 240;
  return result;
}
Element menu(Id id, std::vector<Element> items, Action dismiss) {
  auto result = column(std::move(id), std::move(items));
  result.role = Role::Menu;
  result.control = stack<Role::Menu>();
  result.gap = 0;
  result.action = std::move(dismiss);
  return result;
}
Element labelled(Id id, Element caption, std::vector<Element> controls) {
  std::vector<Element> children{std::move(caption)};
  for (auto &control : controls) {
    children.push_back(std::move(control));
  }
  return row(std::move(id), std::move(children));
}
Element grid(Id id, std::vector<Element> rows) {
  auto result = column(std::move(id), std::move(rows));
  result.role = Role::Grid;
  static const std::shared_ptr<const Control> made = std::make_shared<const GridControl>();
  result.control = made;
  return result;
}
} // namespace desktop::ui
