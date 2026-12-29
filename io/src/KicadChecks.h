// The checks of KiCad and ours under their names, for reading and writing its projects.
#pragma once

#include <utility>

#include "ctrleda/core/Schematic.h"

namespace ctrleda::io::kicad {

// Of the board: KiCad's name, ours.
inline constexpr std::pair<const char*, const char*> kBoardChecks[] = {
    {"clearance", "clearance"}, {"shorting_items", "short"}, {"pth_inside_courtyard", "hole_in_courtyard"}, {"npth_inside_courtyard", "bare_hole_in_courtyard"},
    {"malformed_courtyard", "courtyard_open"}, {"copper_outside_board", "outside_board"}, {"isolated_copper", "isolated_copper"}, {"padstack", "padstack"}, {"padstack_invalid", "padstack"},
    {"through_hole_pad_without_hole", "padstack"}, {"microvia_crosses_core", "micro_via_core"}, {"microvia_spans_dielectrics", "micro_via_span"}, {"track_not_centered_on_via", "track_off_centre"},
    {"hole_aspect_ratio", "hole_aspect"}, {"microvia_stack_depth", "via_stack"}, {"line_width", "line_width"}, {"microvia_drill_out_of_range", "via_drill"}, {"holes_co_located", "hole_to_hole"},
    {"assertion_failure", "assertion"}, {"unconnected_items", "unconnected"}, {"copper_edge_clearance", "edge_clearance"},
    {"invalid_outline", "open_outline"}, {"invalid_outline", "outline_crossing"}, {"hole_clearance", "hole_clearance"}, {"hole_clearance", "hole_clearance_own"}, {"track_width", "track_width"}, {"via_diameter", "via_diameter"},
    {"drill_out_of_range", "via_drill"}, {"drill_out_of_range", "hole_size"}, {"annular_width", "annular_ring"}, {"hole_to_hole", "hole_to_hole"},
    {"hole_near_hole", "hole_to_hole"}, {"courtyards_overlap", "courtyard_overlap"}, {"silk_over_copper", "silk_over_pad"},
    {"track_dangling", "dangling_track"}, {"items_not_allowed", "keepout"}, {"items_not_allowed", "keepout_part"},
    {"skew_out_of_range", "diff_pair_skew"}, {"length_out_of_range", "length_group"}, {"diff_pair_gap_out_of_range", "diff_pair_gap"},
    {"diff_pair_uncoupled_length_too_long", "diff_pair_uncoupled"}, {"solder_mask_bridge", "mask_bridge"},
    {"creepage", "creepage"}, {"via_dangling", "dangling_via"}, {"zone_has_empty_net", "zone_no_net"}, {"zones_intersect", "zones_overlap"},
    {"starved_thermal", "starved_thermal"}, {"connection_width", "connection_width"}, {"text_height", "text_height"}, {"text_thickness", "text_thickness"},
    {"mirrored_text_on_front_layer", "text_mirrored"}, {"text_on_edge_cuts", "text_on_edge"}, {"unresolved_variable", "unresolved_variable"},
    {"silk_edge_clearance", "silk_edge"}, {"silk_overlap", "silk_text_overlap"}, {"duplicate_footprints", "duplicate_footprint"}, {"missing_courtyard", "missing_courtyard"},
    {"missing_footprint", "missing_footprint"}, {"extra_footprint", "extra_footprint"}, {"net_conflict", "net_conflict"}, {"too_many_vias", "via_count"},
    {"track_angle", "track_angle"}, {"track_segment_length", "track_segment"}, {"skew_out_of_range", "skew"}, {"length_out_of_range", "length"}, {"items_not_allowed", "disallowed"},
    {"copper_sliver", "copper_sliver"}, {"footprint_type_mismatch", "footprint_type"}};

// Of the schematic.
inline constexpr std::pair<const char*, const char*> kSchematicChecks[] = {
    {"pin_not_connected", "unconnected_pin"}, {"pin_not_driven", "input_not_driven"}, {"power_pin_not_driven", "power_not_driven"}, {"pin_to_pin", "pin_conflict"}, {"pin_to_pin", "pin_unspecified"},
    {"no_connect_connected", "no_connect_connected"}, {"no_connect_dangling", "no_connect_open"}, {"different_unit_net", "pin_two_nets"}, {"ground_pin_not_ground", "ground_pin"},
    {"wire_dangling", "dangling_wire"}, {"unconnected_wire_endpoint", "dangling_wire"}, {"four_way_junction", "four_way"}, {"endpoint_off_grid", "off_grid"},
    {"label_dangling", "loose_label"}, {"isolated_pin_label", "label_one_pin"}, {"label_multiple_wires", "label_multiple_wires"}, {"single_global_label", "global_label_single"},
    {"same_local_global_label", "label_local_global"}, {"similar_labels", "similar_names"}, {"multiple_net_names", "two_names"}, {"unannotated", "not_annotated"},
    {"unit_value_mismatch", "unit_values"}, {"different_unit_footprint", "unit_footprints"}, {"missing_unit", "unit_missing"}, {"missing_power_pin", "unit_missing_power"},
    {"extra_units", "unit_unknown"}, {"hier_label_mismatch", "hierarchical_label_unconnected"}, {"net_not_bus_member", "bus_member"}, {"bus_to_net_conflict", "bus_net_mixed"},
    {"bus_to_bus_conflict", "bus_no_shared"}, {"bus_definition_conflict", "alias_conflict"}, {"field_name_whitespace", "field_spaces"}, {"unresolved_variable", "text_variable"},
    {"stacked_pin_name", "stacked_pin"}, {"lib_symbol_mismatch", "symbol_changed"}, {"lib_symbol_issues", "symbol_missing"}, {"footprint_link_issues", "footprint_missing"},
    {"footprint_filter", "footprint_filter"}};

// How KiCad weighs two pins on one net as long as nobody changes it: 0 fine, 1 a warning, 2 an error.
inline constexpr int kPinPairs[12][12] = {{0, 0, 0, 0, 0, 0, 1, 0, 0, 0, 0, 2}, {0, 2, 0, 1, 0, 0, 1, 0, 2, 2, 2, 2}, {0, 0, 0, 0, 0, 0, 1, 0, 1, 0, 1, 2}, {0, 1, 0, 0, 0, 0, 1, 1, 2, 1, 1, 2},
                                      {0, 0, 0, 0, 0, 0, 1, 0, 0, 0, 0, 2}, {0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 2}, {1, 1, 1, 1, 1, 0, 1, 1, 1, 1, 1, 2}, {0, 0, 0, 1, 0, 0, 1, 0, 0, 0, 0, 2},
                                      {0, 2, 1, 2, 0, 0, 1, 0, 2, 2, 2, 2}, {0, 2, 0, 1, 0, 0, 1, 0, 2, 0, 0, 2}, {0, 2, 1, 1, 0, 0, 1, 0, 2, 0, 0, 2}, {2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2}};

// Which of its twelve types is which of ours.
inline constexpr std::pair<int, core::PinType> kPinTypes[] = {{0, core::PinType::Input}, {1, core::PinType::Output}, {2, core::PinType::Bidirectional}, {3, core::PinType::TriState}, {4, core::PinType::Passive}, {6, core::PinType::Unspecified}, {7, core::PinType::PowerIn}, {8, core::PinType::PowerOut}, {9, core::PinType::OpenCollector}};

}  // namespace ctrleda::io::kicad
