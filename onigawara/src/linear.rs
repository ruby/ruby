//! `onig_check_linear_time`: whether Onigmo matches a pattern in a time that is
//! linear in the length of the string. That is what `Regexp.linear_time?` tells,
//! though a plan does it for more patterns.

use crate::compile::Regex;
use crate::plan::Op;

pub(crate) fn is_linear(reg: &Regex) -> bool {
    // The lookarounds and the atomic groups around an operation.
    let (mut looks, mut atomic) = (0, 0);
    reg.raw.ops().iter().all(|op| match op {
        Op::Ref { .. } | Op::RefAt { .. } | Op::Has { .. } | Op::Absent { .. } | Op::Call(_) => false,
        Op::Open { .. } | Op::Close { .. } | Op::Group { .. } => looks + atomic == 0,
        // One in another.
        Op::Count(id) => *id == 0,
        Op::Look | Op::Not(_) | Op::NotBehind { .. } => {
            looks += 1;
            atomic == 0
        }
        Op::Atomic => {
            atomic += 1;
            looks == 0 && atomic == 1
        }
        Op::Back | Op::NotEnd => {
            looks -= 1;
            true
        }
        Op::Cut => {
            atomic -= 1;
            true
        }
        _ => true,
    })
}
