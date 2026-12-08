#include "jacardi_employment_yearly.h"

#include "HealthGPS.Core/exception.h"
#include "HealthGPS.Core/identifier.h"

#include <algorithm>
#include <cmath>
#include <fmt/format.h>
#include <unordered_map>
#include <utility>

namespace hgps {
namespace {

// MAHIMA: Stored beside Employment. Finite only while EmploymentDetailed == 2.
const auto unemployment_duration_factor = core::Identifier{"UnemploymentDuration"};

double pos_cube(double z) {
    // MAHIMA: Truncated power used by every restricted cubic spline in this file.
    // (z)+ is zero when z is negative, so a knot that the person has not reached yet
    // contributes nothing. Cubing the positive part is what bends the age curve between
    // knots; a plain age term would stay a straight line. Both the yearly AgeSpline and
    // the static AgeRcs formulas are built only from these truncated cubes.
    const double p = (std::max)(z, 0.0);
    return p * p * p;
}

bool anchor_matches(const EmploymentYearlyTables::Anchor &anchor, int gender_code, unsigned int age,
                    double age_equation, int education_id, int threshold_age) {
    // MAHIMA: An anchor is a constant added to one category's score after the regression,
    // so the simulated shares stay close to the Labour Force Survey even though the
    // equations were fit on EU-SILC. A row matches only when every condition below holds.
    // Several rows can match the same person (for example k and delta_E both on Employed);
    // the caller adds every match, including when the category is the person's own From.
    if (anchor.gender != gender_code) {
        return false;
    }
    // MAHIMA: delta_E uses the equation age ã because it corrects the age shape of the
    // regression, and that shape moves with the pension reform from 55. Every other anchor
    // (k, delta_R, delta_Un, u01) uses the person's actual age. The band is closed on the
    // left and open on age_to+1, so a fractional ã such as 59.5 still sits in the 55–59 row.
    const double x = anchor.equation_age ? age_equation : static_cast<double>(age);
    if (x < static_cast<double>(anchor.age_from) || x >= static_cast<double>(anchor.age_to) + 1.0) {
        return false;
    }
    // MAHIMA: An empty education_id in the CSV is stored as -1 and matches every education.
    // k and u01 set a specific education_id and must not leak onto other ISCED levels.
    if (anchor.education_id >= 0 && anchor.education_id != education_id) {
        return false;
    }
    // MAHIMA: "below statutory age" means actual age < this year's threshold_age, not ã.
    // "always" has below_statutory false, so those rows are not cut off at the pension age.
    // MAHIMA: std::cmp_less compares the unsigned age with the signed threshold without
    // narrowing age first (age can be above 127 in principle; the pension age is a small int).
    return !anchor.below_statutory || std::cmp_less(age, threshold_age);
}

std::array<double, EmploymentYearlyTables::category_count>
softmax_active(const std::array<double, EmploymentYearlyTables::category_count> &logits,
               const std::array<bool, EmploymentYearlyTables::category_count> &active) {
    // MAHIMA: Softmax runs only over categories that have coefficient rows for this From.
    // Moves seen fewer than 10 times in EU-SILC (Student→Unable, Student→Domestic,
    // Unable→Student, Domestic→Student) have no rows. They stay probability 0 and must
    // not enter the denominator, otherwise a zero logit would steal share from real moves.
    // Subtracting the max active logit keeps exp() from overflowing when a score is large.
    double max_score = -std::numeric_limits<double>::infinity();
    int active_count = 0;
    for (std::size_t i = 0; i < active.size(); ++i) {
        if (active[i]) {
            max_score = (std::max)(max_score, logits[i]);
            ++active_count;
        }
    }
    if (active_count == 0) {
        throw core::HgpsException{"JACARDI employment yearly SCORE: no active category"};
    }

    double sum_exp = 0.0;
    std::array<double, EmploymentYearlyTables::category_count> probs{};
    for (std::size_t i = 0; i < logits.size(); ++i) {
        if (!active[i]) {
            continue;
        }
        probs[i] = std::exp(logits[i] - max_score);
        sum_exp += probs[i];
    }
    for (std::size_t i = 0; i < probs.size(); ++i) {
        if (active[i]) {
            probs[i] /= sum_exp;
        }
    }
    return probs;
}

int draw_active(const std::array<double, EmploymentYearlyTables::category_count> &probs,
                Random &rng) {
    // MAHIMA: Inverse CDF over categories 1..6 in order (same DRAW rule as the static package).
    const double u = rng.next_double();
    double running = 0.0;
    int last_positive = EmploymentYearlyTables::category_max;
    for (int cat = EmploymentYearlyTables::category_min;
         cat <= EmploymentYearlyTables::category_max; ++cat) {
        const double p = probs[static_cast<std::size_t>(cat - 1)];
        if (p > 0.0) {
            last_positive = cat;
        }
        running += p;
        if (running > u) {
            return cat;
        }
    }
    return last_positive;
}

} // namespace

void EmploymentYearlyTables::set_coefficients(
    std::unordered_map<int, std::vector<std::pair<std::string, double>>> by_from_category) {
    coefficients_.clear();
    coefficients_.reserve(by_from_category.size());
    for (auto &[key, terms] : by_from_category) {
        std::vector<Term> stored;
        stored.reserve(terms.size());
        for (const auto &[name, coefficient] : terms) {
            stored.emplace_back(Term{.factor = parse_factor(name), .coefficient = coefficient});
        }
        coefficients_.emplace(key, std::move(stored));
    }
    has_transitions_ = !coefficients_.empty() && !pension_.empty() && has_education_map_;
}

void EmploymentYearlyTables::set_knots(std::array<KnotSet, category_count + 1> knots) {
    knots_ = knots;
}

void EmploymentYearlyTables::set_education_map(std::array<EducationFactors, 8> education_map) {
    education_map_ = education_map;
    has_education_map_ = true;
    has_transitions_ = !coefficients_.empty() && !pension_.empty() && has_education_map_;
}

void EmploymentYearlyTables::set_anchors(std::vector<Anchor> anchors) {
    anchors_ = std::move(anchors);
}

void EmploymentYearlyTables::set_pension(std::unordered_map<int, PensionYear> by_year) {
    pension_ = std::move(by_year);
    has_transitions_ = !coefficients_.empty() && !pension_.empty() && has_education_map_;
}

void EmploymentYearlyTables::set_duration_shares(std::vector<DurationBand> bands) {
    duration_bands_ = std::move(bands);
}

int EmploymentYearlyTables::coef_key(int from_id, int category) noexcept {
    return (from_id << 3) | category;
}

EmploymentYearlyTables::FactorId EmploymentYearlyTables::parse_factor(const std::string &name) {
    // MAHIMA: Intern once at load so the yearly SCORE loop does not compare strings.
    static const std::unordered_map<std::string, FactorId> ids{
        {"Intercept", FactorId::intercept},        {"Age", FactorId::age},
        {"AgeSpline1", FactorId::spline1},         {"AgeSpline2", FactorId::spline2},
        {"AgeSpline3", FactorId::spline3},         {"Gender", FactorId::gender},
        {"EducationScore", FactorId::edu_score},   {"EducationISCED02", FactorId::isced02},
        {"EducationTertiary", FactorId::tertiary}, {"Duration1plus", FactorId::duration1},
        {"Duration2plus", FactorId::duration2},
    };
    const auto it = ids.find(name);
    if (it == ids.end()) {
        throw core::HgpsException{
            fmt::format("JACARDI employment yearly: unknown factor '{}'", name)};
    }
    return it->second;
}

double EmploymentYearlyTables::equation_age(unsigned int age, double shift) {
    // MAHIMA: The yearly equations were estimated against today's pension age. As the
    // statutory age rises, people from 55 onward are treated as younger by `shift` so the
    // age shape (and delta_E, which uses this same ã) moves with the reform.
    // shift is 0 through 2027, +0.25 a year in 2028–2034, and 2 from 2035 (ã can be
    // fractional, e.g. 61.75). Ages under 55 are not shifted. After the shift, cap at 80
    // so the splines stay inside the knot range the partner estimated.
    const double shifted = std::cmp_greater_equal(age, age_shift_from)
                               ? static_cast<double>(age) - shift
                               : static_cast<double>(age);
    return (std::min)(shifted, static_cast<double>(age_cap));
}

std::array<double, 3> EmploymentYearlyTables::age_splines(double age_equation,
                                                          const KnotSet &knots) {
    // MAHIMA: Restricted cubic spline of the equation age ã, with knots that depend on last
    // year's status (From). Do not reuse the hard-coded static AgeRcs knots (21, 24, 28, 43,
    // 55, 66, 80). Partner formula, j = 1 .. K-2, (z)+ = max(z, 0):
    //   AgeSpline_j = [ (ã-t_j)+^3
    //                   - (ã-t_{K-1})+^3 * (t_K - t_j) / (t_K - t_{K-1})
    //                   + (ã-t_K)+^3 * (t_{K-1} - t_j) / (t_K - t_{K-1}) ]
    //                 / (t_K - t_1)^2
    // Employed and Retired have K=5 so three splines. Student has K=3 so only AgeSpline1.
    // Unemployed, Unable, and Domestic have K=0: no spline factors, return zeros.
    // Check at ã=60: Employed 18.3139, 3.1230, 0.6214; Retired 14.8776, 0, 0; Student 2.0401.
    std::array<double, 3> out{};
    if (knots.n_knots < 3) {
        return out;
    }
    const int last = knots.n_knots - 1;
    const double t1 = knots.knots[0];
    const double t_penultimate = knots.knots[static_cast<std::size_t>(last - 1)];
    const double t_last = knots.knots[static_cast<std::size_t>(last)];
    const double span = t_last - t_penultimate;
    const double scale = (t_last - t1) * (t_last - t1);
    // MAHIMA: A restricted cubic spline with K knots has K-2 basis functions, so the loop
    // stops before the last two knots. Those two knots are not extra outputs: they are the
    // constraints that force the curve to be linear past the last knot. For each earlier
    // knot t_j the numerator is three pieces:
    //   (ã - t_j)+^3                         the cube that starts at this knot
    //   minus (ã - t_{K-1})+^3 * (t_K-t_j)/(t_K-t_{K-1})
    //                                        cancels the cubic so the tail stays linear
    //   plus  (ã - t_K)+^3 * (t_{K-1}-t_j)/(t_K-t_{K-1})
    //                                        the matching term at the final knot
    // Dividing by (t_K - t_1)^2 puts every From on a comparable scale. Parentheses keep
    // the subtract-then-add order that clang-tidy would otherwise flag as ambiguous.
    const int n_spline = knots.n_knots - 2;
    for (int j = 0; j < n_spline; ++j) {
        const double tj = knots.knots[static_cast<std::size_t>(j)];
        const double numerator = pos_cube(age_equation - tj) -
                                 (pos_cube(age_equation - t_penultimate) * (t_last - tj) / span) +
                                 (pos_cube(age_equation - t_last) * (t_penultimate - tj) / span);
        out[static_cast<std::size_t>(j)] = numerator / scale;
    }
    return out;
}

double EmploymentYearlyTables::next_duration(int new_id, int previous_id,
                                             double previous_duration) {
    // MAHIMA: unemployment_duration D exists only while employment_id is 2 (Unemployed).
    // D=0 means unemployed less than a year, 1 means 1–2 years, 2 means 2 years or more.
    // Any other new status clears D (NaN). A new spell of unemployment starts at 0.
    // Staying unemployed increments D and stops at 2, which is what Duration1plus (D>=1)
    // and Duration2plus (D==2) read on the next year's From=Unemployed equation.
    if (new_id != unemployed_id) {
        // MAHIMA: Any other status ends the spell. Store NaN so Duration1plus and
        // Duration2plus are not applied next year, and so a later new spell starts at 0
        // rather than continuing an old count.
        return missing;
    }
    if (previous_id != unemployed_id || !std::isfinite(previous_duration)) {
        // MAHIMA: Newly unemployed this year. Last year was some other status, or D was
        // missing. The spell has lasted less than a year, so D is 0. The start-of-life
        // draw from the duration-share file is a different path and does not come through
        // here.
        return 0.0;
    }
    // MAHIMA: Still unemployed. Add one year and stop at 2. D = 2 means two years or more,
    // which is the last category the partner defined. Next year's From = Unemployed
    // equation reads this value as Duration1plus (D >= 1) and Duration2plus (D == 2).
    return (std::min)(previous_duration + 1.0, static_cast<double>(duration_max));
}

const EmploymentYearlyTables::PensionYear &EmploymentYearlyTables::pension_for(int year) const {
    const int capped = year > max_year ? max_year : year;
    const auto it = pension_.find(capped);
    if (it == pension_.end()) {
        throw core::HgpsException{
            fmt::format("JACARDI employment yearly: no statutory row for year {}", capped)};
    }
    return it->second;
}

double EmploymentYearlyTables::factor_value(FactorId factor, double age_equation,
                                            const std::array<double, 3> &splines, int gender_code,
                                            const EducationFactors &education, int duration) {
    switch (factor) {
    case FactorId::intercept:
        return 1.0;
    case FactorId::age:
        return age_equation;
    case FactorId::spline1:
        return splines[0];
    case FactorId::spline2:
        return splines[1];
    case FactorId::spline3:
        return splines[2];
    case FactorId::gender:
        return static_cast<double>(gender_code);
    case FactorId::edu_score:
        return education.score;
    case FactorId::isced02:
        return education.isced02;
    case FactorId::tertiary:
        return education.tertiary;
    case FactorId::duration1:
        // MAHIMA: Duration1plus is 1 once the person has already been unemployed for at least
        // one full year (D is 1 or 2). A brand-new spell has D = 0, so this factor is off.
        // SCORE reads last year's D, before next_duration increments it.
        return duration >= 1 ? 1.0 : 0.0;
    case FactorId::duration2:
        // MAHIMA: Duration2plus is 1 only at the cap D = 2 (unemployed two years or more).
        // It is not the same as Duration1plus: someone in their second year (D = 1) has
        // Duration1plus on and Duration2plus off. Both factors are zero unless From is
        // Unemployed, because other From-equations do not list them.
        return duration >= duration_max ? 1.0 : 0.0;
    }
    throw core::HgpsException{"JACARDI employment yearly: unhandled factor id"};
}

void EmploymentYearlyTables::add_anchors(std::array<double, category_count> &logits,
                                         const std::array<bool, category_count> &active,
                                         int gender_code, unsigned int age, double age_equation,
                                         int education_id, int threshold_age) const {
    // MAHIMA: 56 anchor rows. Several can hit one category; add every match, including From.
    for (const auto &anchor : anchors_) {
        if (anchor.category < category_min || anchor.category > category_max) {
            continue;
        }
        const auto index = static_cast<std::size_t>(anchor.category - 1);
        // MAHIMA: An anchor must not revive a category that has no coefficient rows.
        // Those moves (Student to Unable or Domestic, and the reverse) stay probability 0.
        // Adding a constant onto an inactive logit would put them back into the softmax.
        if (!active[index]) {
            continue;
        }
        if (anchor_matches(anchor, gender_code, age, age_equation, education_id, threshold_age)) {
            logits[index] += anchor.value;
        }
    }
}

EmploymentYearlyTables::Score EmploymentYearlyTables::score(int year, int from_id, unsigned int age,
                                                            int gender_code, int education_id,
                                                            int duration) const {
    if (!has_transitions_) {
        throw core::HgpsException{"JACARDI employment yearly SCORE: tables not loaded"};
    }
    if (from_id < category_min || from_id > category_max) {
        throw core::HgpsException{
            fmt::format("JACARDI employment yearly SCORE: from_id {} out of 1..6", from_id)};
    }
    if (education_id < 1 || education_id > 7) {
        throw core::HgpsException{fmt::format(
            "JACARDI employment yearly SCORE: education_id {} out of 1..7", education_id)};
    }

    const auto &pension = pension_for(year);
    const double age_equation = equation_age(age, pension.shift);
    const auto splines = age_splines(age_equation, knots_[static_cast<std::size_t>(from_id)]);
    const auto &education = education_map_[static_cast<std::size_t>(education_id)];

    Score out;
    for (int cat = category_min; cat <= category_max; ++cat) {
        const auto it = coefficients_.find(coef_key(from_id, cat));
        const auto index = static_cast<std::size_t>(cat - 1);
        if (it == coefficients_.end()) {
            // MAHIMA: This From has no equation for this destination. The partner dropped
            // transitions seen fewer than 10 times in EU-SILC, which is why Student never
            // has rows into Unable or Domestic, and Unable and Domestic never have rows
            // into Student. Leave active false and the logit at 0. softmax_active then
            // keeps the probability at 0 and leaves the category out of the denominator,
            // so the remaining categories still sum to 1. Do not treat a missing row as a
            // zero score that still competes.
            continue;
        }
        out.active[index] = true;
        double logit = 0.0;
        for (const auto &term : it->second) {
            logit += term.coefficient * factor_value(term.factor, age_equation, splines,
                                                     gender_code, education, duration);
        }
        out.logit[index] = logit;
    }
    add_anchors(out.logit, out.active, gender_code, age, age_equation, education_id,
                pension.threshold_age);
    out.probability = softmax_active(out.logit, out.active);
    return out;
}

double EmploymentYearlyTables::draw_start_duration(unsigned int age, int gender_code,
                                                   Random &rng) const {
    const DurationBand *band = nullptr;
    for (const auto &row : duration_bands_) {
        if (row.gender == gender_code && std::cmp_greater_equal(age, row.age_from) &&
            std::cmp_less_equal(age, row.age_to)) {
            band = &row;
            break;
        }
    }
    if (band == nullptr) {
        throw core::HgpsException{
            fmt::format("JACARDI employment yearly: no start-duration row for age {} gender {}",
                        age, gender_code)};
    }

    // MAHIMA: Categories D0, D1, D2 in that order. One uniform draw.
    const double u = rng.next_double();
    double running = 0.0;
    int chosen = duration_max;
    for (int d = 0; d <= duration_max; ++d) {
        running += band->share[static_cast<std::size_t>(d)];
        if (running > u) {
            chosen = d;
            break;
        }
    }
    return static_cast<double>(chosen);
}

EmploymentYearlyTables::State
EmploymentYearlyTables::finish_retired(int detailed_id,
                                       const EmploymentStaticTables &static_tables) {
    State out;
    out.detailed_id = static_cast<double>(detailed_id);
    out.cat4_id = static_cast<double>(static_tables.recode(detailed_id));
    out.duration = missing;
    return out;
}

EmploymentYearlyTables::State
EmploymentYearlyTables::transition(unsigned int age, int gender_code, int education_id, int year,
                                   const State &current,
                                   const EmploymentStaticTables &static_tables, Random &rng) const {
    const int from_id = static_cast<int>(current.detailed_id);
    const int duration = std::isfinite(current.duration) ? static_cast<int>(current.duration) : 0;
    const auto scored = score(year, from_id, age, gender_code, education_id, duration);
    const int drawn = draw_active(scored.probability, rng);
    State out;
    out.detailed_id = static_cast<double>(drawn);
    out.cat4_id = static_cast<double>(static_tables.recode(drawn));
    out.duration = next_duration(drawn, from_id, current.duration);
    return out;
}

EmploymentYearlyTables::State
EmploymentYearlyTables::step(unsigned int age, core::Gender gender, int education_id, int year,
                             const State &current, const EmploymentStaticTables &static_tables,
                             Random &rng) const {
    // MAHIMA: Yearly step, partner order (17 Nov 2026), after ageing and after education.
    // 1. Under 19: both employment ids and D stay missing. Clearing here also drops a status
    //    that a clone or a recycled slot might still be carrying.
    // 2. No status yet at 19+: this is the first assignment. Use the static SCORE/DRAW/recode
    //    only, and if that draw is Unemployed also draw D from the start-duration shares.
    //    Return immediately. Do not also run the yearly transition in this same year — the
    //    person has only just received a status, and a second draw would move them before
    //    they have spent a year in it. The static model must not have filled employment
    //    earlier in this year, or this branch would never see a missing status.
    if (age <= EmploymentStaticTables::age_missing_max) {
        return State{};
    }
    if (!std::isfinite(current.detailed_id)) {
        const auto assigned = static_tables.initialise(age, gender, education_id, rng);
        State out;
        out.detailed_id = assigned.detailed_id;
        out.cat4_id = assigned.cat4_id;
        if (std::isfinite(assigned.detailed_id) &&
            static_cast<int>(assigned.detailed_id) == unemployed_id) {
            out.duration =
                draw_start_duration(age, EmploymentStaticTables::gender_code(gender), rng);
        }
        return out;
    }

    const auto &pension = pension_for(year);
    const int detailed = static_cast<int>(current.detailed_id);
    const int g = EmploymentStaticTables::gender_code(gender);
    // MAHIMA: Statutory retirement. threshold_age is floor(65 + shift). Someone already
    // Retired at or above that age stays Retired with no draw — they cannot go back to work.
    // Everyone else at or above the threshold (including the employed) is forced to Retired:
    // strictly above the threshold always, and exactly on the threshold with probability
    // retired_share_at_threshold (1 when the statutory age is a whole number, 0.75/0.5/0.25
    // in the quarter-year reform steps). One uniform draw. If they are not selected, they
    // fall through to the yearly equation, which is how a person landing exactly on the
    // threshold can remain in work for that one year.
    if (detailed == retired_id && std::cmp_greater_equal(age, pension.threshold_age)) {
        return finish_retired(retired_id, static_tables);
    }
    if (std::cmp_greater_equal(age, pension.threshold_age)) {
        const bool forced = std::cmp_greater(age, pension.threshold_age) ||
                            rng.next_double() < pension.retired_share;
        if (forced) {
            return finish_retired(retired_id, static_tables);
        }
    }
    return transition(age, g, education_id, year, current, static_tables, rng);
}

void set_person_unemployment_duration(Person &person, double duration) {
    person.risk_factors[unemployment_duration_factor] = duration;
}

double get_person_unemployment_duration(const Person &person) {
    const auto it = person.risk_factors.find(unemployment_duration_factor);
    if (it == person.risk_factors.end()) {
        return EmploymentYearlyTables::missing;
    }
    return it->second;
}

} // namespace hgps
